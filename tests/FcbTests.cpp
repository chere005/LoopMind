#include "TestRig.h"
#include "midi/Fcb1010Profile.h"
#include "model/AppSettings.h"
#include "model/BoardController.h"

namespace
{
using namespace lmtest;

/** A Program Change from the FCB1010: switch n (1..10) in bank 0 sends program n - 1. */
void fcbSwitch (Rig& rig, int number, int channel = 2)
{
    juce::MidiBuffer messages;
    messages.addEvent (juce::MidiMessage::programChange (channel, number - 1), 0);
    rig.block (1, &messages);
}

void fcbCc (Rig& rig, int cc, int value, int channel = 2)
{
    juce::MidiBuffer messages;
    messages.addEvent (juce::MidiMessage::controllerEvent (channel, cc, value), 0);
    rig.block (64, &messages);
}

void fbvPress (Rig& rig, int cc)
{
    for (const auto value : { 127, 0 })
    {
        juce::MidiBuffer messages;
        messages.addEvent (juce::MidiMessage::controllerEvent (1, cc, value), 0);
        rig.block (1, &messages);
    }
}

int match (const MidiMapping& mapping, const juce::MidiMessage& m, MidiMatch* hits, BoardMode mode = BoardMode::Loop)
{
    return mapping.match (m.getRawData(), m.getRawDataSize(), hits, 4, mode);
}

bool footMessage (const MidiMapping& mapping, const juce::MidiMessage& m)
{
    return mapping.isFootControllerMessage (m.getRawData(), m.getRawDataSize());
}

class Fcb1010ProfileTest : public juce::UnitTest
{
public:
    Fcb1010ProfileTest() : juce::UnitTest ("Fcb1010Profile", "MIDI") {}

    void runTest() override
    {
        const juce::String en = juce::String::fromUTF8 ("\xe2\x80\x93");

        beginTest ("profile: Program Change 0-9 and CC 27 / 7 on channel 2 and nothing on other channels");
        {
            MidiMapping mapping;
            MidiMatch hits[4];
            const Target expected[10] {
                Target::action (Action::FcbTrack1), Target::action (Action::FcbTrack2), Target::action (Action::FcbTrack3),
                Target::action (Action::FcbTrack4), Target::action (Action::ToggleFcbTrackPage),
                Target::action (Action::FcbScene1), Target::action (Action::FcbScene2), Target::action (Action::FcbScene3),
                Target::action (Action::FcbScene4), Target::action (Action::ToggleFcbScenePage) };
            for (int program = 0; program < 10; ++program)
            {
                expectEquals (match (mapping, juce::MidiMessage::programChange (2, program), hits), 1);
                expect (hits[0].target == expected[program], "program " + juce::String (program));
                expect (! hits[0].released);
                expect (hits[0].mapping.holdFor (BoardMode::Loop) == Action::Count);   // press-only
                for (const auto other : { 1, 3, 10, 16 })
                    expectEquals (match (mapping, juce::MidiMessage::programChange (other, program), hits), 0);
            }
            expectEquals (match (mapping, juce::MidiMessage::programChange (2, 10), hits), 0);

            expectEquals (match (mapping, juce::MidiMessage::controllerEvent (2, 27, 64), hits), 1);
            expect (hits[0].target == Target::continuous (Continuous::LiveTrackFader));
            expectWithinAbsoluteError (hits[0].value, 64.0f / 127.0f, 1.0e-6f);
            expectEquals (match (mapping, juce::MidiMessage::controllerEvent (2, 7, 127), hits), 1);
            expect (hits[0].target == Target::continuous (Continuous::MasterFader));
            expectWithinAbsoluteError (hits[0].value, 1.0f, 1.0e-6f);
            expectEquals (match (mapping, juce::MidiMessage::controllerEvent (1, 7, 100), hits), 0);
            expectEquals (match (mapping, juce::MidiMessage::controllerEvent (3, 27, 100), hits), 0);
            // channel 1 CC 27 is the FBV's REVERB, not the FCB's pedal
            expectEquals (match (mapping, juce::MidiMessage::controllerEvent (1, 27, 127), hits), 1);
            expect (hits[0].mapping.boardSlot == BoardSlot::Reverb);
            for (const auto& row : FbvLoopMindProfile::kRows)   // the FBV's profile is untouched
                expectEquals (match (mapping, juce::MidiMessage::controllerEvent (1, row.cc, 127), hits), 1);

            expect (mapping.isMapped (juce::MidiMessage::programChange (2, 3).getRawData(), 2));
            expect (! mapping.isMapped (juce::MidiMessage::programChange (1, 3).getRawData(), 2));
            expect (footMessage (mapping, juce::MidiMessage::programChange (2, 3)));
            expect (footMessage (mapping, juce::MidiMessage::controllerEvent (2, 7, 5)));
            expect (! footMessage (mapping, juce::MidiMessage::programChange (1, 3)));
            expect (! footMessage (mapping, juce::MidiMessage::controllerEvent (1, 7, 5)));
            expect (! footMessage (mapping, juce::MidiMessage::controllerEvent (1, 28, 5)));   // an FBV CC takes the board's path
            expect (! footMessage (mapping, juce::MidiMessage::noteOn (2, 60, (juce::uint8) 100)));
        }

        beginTest ("learned bindings win over the profile and survive the settings round trip");
        {
            MidiMapping mapping;
            MidiMatch hits[4];
            mapping.bind (Target::action (Action::StopAll), { MidiBinding::Type::Program, 2, 0, TriggerMode::Press });
            expectEquals (match (mapping, juce::MidiMessage::programChange (2, 0), hits), 1);   // switch 1's control now stops all
            expect (hits[0].target == Target::action (Action::StopAll));
            expectEquals (match (mapping, juce::MidiMessage::programChange (2, 1), hits), 1);   // the others stay
            expect (hits[0].target == Target::action (Action::FcbTrack2));
            mapping.bind (Target::continuous (Continuous::LiveTrackFader), { MidiBinding::Type::CC, 5, 11, TriggerMode::Press });
            expectEquals (match (mapping, juce::MidiMessage::controllerEvent (2, 27, 90), hits), 0);   // pedal A moved: CC 27 yields
            expectEquals (match (mapping, juce::MidiMessage::controllerEvent (5, 11, 90), hits), 1);
            expect (hits[0].target == Target::continuous (Continuous::LiveTrackFader));
            expect (footMessage (mapping, juce::MidiMessage::controllerEvent (5, 11, 90)));
            expect (! footMessage (mapping, juce::MidiMessage::controllerEvent (2, 27, 90)));
            mapping.bind (Target::action (Action::ToggleFcbTrackPage), { MidiBinding::Type::Program, 3, 20, TriggerMode::Press });
            expectEquals (match (mapping, juce::MidiMessage::programChange (2, 4), hits), 0);
            expectEquals (match (mapping, juce::MidiMessage::programChange (3, 20), hits), 1);
            expect (hits[0].target == Target::action (Action::ToggleFcbTrackPage));

            MidiMapping restored;
            restored.fromVar (mapping.toVar());
            expectEquals (match (restored, juce::MidiMessage::programChange (3, 20), hits), 1);
            expect (hits[0].target == Target::action (Action::ToggleFcbTrackPage));
            expectEquals (match (restored, juce::MidiMessage::controllerEvent (5, 11, 90), hits), 1);
            expect (hits[0].target == Target::continuous (Continuous::LiveTrackFader));
            expectEquals (match (restored, juce::MidiMessage::programChange (2, 4), hits), 0);

            for (const auto a : { Action::FcbTrack1, Action::FcbTrack4, Action::FcbScene1, Action::FcbScene4, Action::ToggleFcbTrackPage, Action::ToggleFcbScenePage })
                expect (juce::String (actionName (a)).startsWith ("FCB"));
            expect (juce::String (continuousName (Continuous::LiveTrackFader)).contains ("Live track volume"));
            expect (juce::String (continuousName (Continuous::MasterFader)).contains ("Master volume"));
        }

        beginTest ("learning an FCB control takes Program Change and CC from any port, nothing else");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            const auto pc = juce::MidiMessage::programChange (4, 33);
            const auto note = juce::MidiMessage::noteOn (1, 60, (juce::uint8) 90);
            expect (! engine.isLearningFootController (pc.getRawData(), 2));
            engine.beginLearn (engine.mapping().prepareEntry (Target::action (Action::FcbScene2), BoardSlot::None));
            expect (engine.isLearningFootController (pc.getRawData(), 2));
            expect (! engine.isLearningFootController (note.getRawData(), 3));
            engine.cancelLearn();
            engine.beginLearn (engine.mapping().prepareEntry (Target::action (Action::StopAll), BoardSlot::None));
            expect (! engine.isLearningFootController (pc.getRawData(), 2));   // another control's learn is not the FCB's
            engine.cancelLearn();
        }

        beginTest ("switches 1-4: the FBV A-D cycle on tracks 1-4, then 5-8 after switch 5; a switch past the last track adds it");
        {
            // the same presses on the FBV (A = CC 28) and the FCB (switch 1) end in the same states
            Rig fcb (1000, 4, 0, 4), fbv (1000, 4, 0, 4);
            for (auto* rig : { &fcb, &fbv })
                rig->post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            std::vector<ClipState> seen;
            for (int i = 0; i < 5; ++i)
            {
                fcbSwitch (fcb, 1);
                fbvPress (fbv, 28);
                fcb.run (300);
                fbv.run (300);
                expect (fcb.state (0, 0) == fbv.state (0, 0), "press " + juce::String (i));
                seen.push_back (fcb.state (0, 0));
            }
            expect (seen[0] == ClipState::Recording, "1");
            expect (seen[1] == ClipState::Playing, "2");
            expect (seen[2] == ClipState::Overdubbing, "3");
            expect (seen[3] == ClipState::Playing, "4");
            expect (seen[4] == ClipState::Overdubbing, "5");
            expectEquals (fcb.engine->transport().selectedTrack.load(), 0);
            fcbSwitch (fcb, 3);
            fcb.run (50);
            expect (fcb.state (2, 0) == ClipState::Recording, "t3");
            expectEquals (fcb.engine->transport().selectedTrack.load(), 2);
            expect (fcb.state (0, 0) == ClipState::Overdubbing, "t1 untouched");   // the others are not touched

            expect (fcb.engine->fcbPages() == Engine::FcbPages { 0, 0 });
            fcbSwitch (fcb, 5);   // the track page: 5-8
            expect (fcb.engine->fcbPages() == Engine::FcbPages { 1, 0 });
            fcbSwitch (fcb, 2);   // track 6 does not exist yet: it is added and records
            fcb.run (50);
            expectEquals (fcb.engine->transport().numTracks.load(), 6);
            expect (fcb.state (5, 0) == ClipState::Recording);
            expectEquals (fcb.engine->transport().selectedTrack.load(), 5);
            expect (fcb.state (1, 0) == ClipState::Empty, "t2");
            fcbSwitch (fcb, 2);   // closes track 6's loop (at the scene's loop end)
            fcb.run (700);
            expect (fcb.state (5, 0) == ClipState::Playing, "t6 plays");
            fcbSwitch (fcb, 5);   // back to 1-4
            expect (fcb.engine->fcbPages() == Engine::FcbPages { 0, 0 });
            fcbSwitch (fcb, 1);
            fcb.run (50);
            expect (fcb.state (0, 0) == ClipState::Playing, "t1 again");       // track 1 again
            expectEquals (fcb.callbackAllocations, 0LL);
            expectEquals (fbv.callbackAllocations, 0LL);

            Rig small (1000, 4, 0, 1);   // a one-track project: switch 4 adds tracks 2-4 and records the 4th
            small.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            fcbSwitch (small, 4);
            small.run (50);
            expectEquals (small.engine->transport().numTracks.load(), 4);
            expect (small.state (3, 0) == ClipState::Recording);
            expectEquals (small.callbackAllocations, 0LL);
        }

        beginTest ("press mode MUTE: a press on a playing loop mutes it, as an FBV A-D press does");
        {
            Rig rig (1000, 4, 0, 4);
            rig.engine->setPressMode (PressMode::Mute);
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            fcbSwitch (rig, 2);
            rig.run (300);
            fcbSwitch (rig, 2);
            rig.run (50);
            expect (rig.state (1, 0) == ClipState::Playing);
            fcbSwitch (rig, 2);
            rig.run (50);
            expect (rig.state (1, 0) == ClipState::Playing);
            expect (rig.engine->trackParams (1).mute.load());
            expectEquals (rig.callbackAllocations, 0LL);
        }

        for (const auto immediate : { false, true })
        {
            beginTest (immediate ? "switches 6-9: scenes 1-4 / 5-8, scene switch Immediately: the scene takes over on the press"
                                 : "switches 6-9: scenes 1-4 / 5-8, scene switch At loop end: the playing scene finishes its loop");
            Rig f;   // 48 kHz
            for (int t = 0; t < kMaxTracks; ++t)
                f.engine->trackParams (t).monitor.store (false);
            f.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Free);
            f.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            f.engine->setSceneSwitch (immediate ? SceneSwitch::Immediate : SceneSwitch::LoopEnd);
            const int64_t loop = 48000;
            std::vector<float> ones ((size_t) loop, 1.0f);
            const float* data[1] = { ones.data() };
            for (const auto scene : { 0, 1, 4, 5 })
                expect (f.engine->installClip (0, scene, data, 1, loop));
            f.run (1024);

            fcbSwitch (f, 6);   // scene 1: nothing plays yet, it starts
            f.run (20000);
            expect (f.state (0, 0) == ClipState::Playing);
            fcbSwitch (f, 7);   // scene 2
            f.run (256);
            if (immediate)
            {
                expect (f.state (0, 1) == ClipState::Playing);
                expect (f.state (0, 0) == ClipState::Stopped);
            }
            else
            {
                expect (f.state (0, 0) == ClipState::Playing);
                expect (f.slot (0, 1).getPending() == Pending::Play);
                f.run ((int) loop);
                expect (f.state (0, 1) == ClipState::Playing);
                expect (f.state (0, 0) == ClipState::Stopped);
            }
            expectEquals (f.engine->transport().selectedScene.load(), 1);

            fcbSwitch (f, 9);   // scene 4 is empty: it becomes the selected one, nothing starts
            f.run (256);
            expectEquals (f.engine->transport().selectedScene.load(), 3);
            expect (f.state (0, 3) == ClipState::Empty);

            fcbSwitch (f, 10);  // the scene page: 5-8
            expect (f.engine->fcbPages() == Engine::FcbPages { 0, 1 });
            fcbSwitch (f, 6);   // scene 5
            f.run (256);
            expectEquals (f.engine->transport().selectedScene.load(), 4);
            if (immediate)
            {
                expect (f.state (0, 4) == ClipState::Playing);
                expect (f.state (0, 1) == ClipState::Stopped);
            }
            else
            {
                expect (f.slot (0, 4).getPending() == Pending::Play);
                f.run ((int) loop);
                expect (f.state (0, 4) == ClipState::Playing);
            }
            fcbSwitch (f, 8);   // scene 7: empty, selected
            expectEquals (f.engine->transport().selectedScene.load(), 6);
            fcbSwitch (f, 5);   // the track page toggles on its own: the scene page stays
            expect (f.engine->fcbPages() == Engine::FcbPages { 1, 1 });
            expectEquals (f.callbackAllocations, 0LL);
        }

        beginTest ("the FCB's pages are its own (the FBV's A-D paging does not move them), named in the status bar and saved");
        {
            Rig rig (1000, 4, 0, 8);
            auto& engine = *rig.engine;
            fcbSwitch (rig, 5);
            fcbSwitch (rig, 10);
            fbvPress (rig, 22);   // BANK UP pages A-D
            expectEquals (engine.boardSwitches().trackPage, 1);
            expect (engine.fcbPages() == Engine::FcbPages { 1, 1 });
            fcbSwitch (rig, 5);
            expectEquals (engine.boardSwitches().trackPage, 1);
            expect (engine.fcbPages() == Engine::FcbPages { 0, 1 });

            ProjectInfo project;
            BoardController controller { engine, project, juce::File() };
            juce::StringArray messages;
            controller.onStatus = [&messages] (const juce::String& m) { messages.add (m); };
            controller.update();
            const auto text = messages.joinIntoString ("\n");
            expect (text.contains ("FCB tracks 5" + en + "8"), text);
            expect (text.contains ("FCB scenes 5" + en + "8"), text);
            expect (text.contains ("FCB tracks 1" + en + "4"), text);

            AppSettings saved;
            saved.fcbTrackPage = engine.fcbPages().trackPage;
            saved.fcbScenePage = engine.fcbPages().scenePage;
            const auto file = juce::File::createTempFile (".json");
            expect (saved.save (file));
            AppSettings loaded;
            expect (loaded.load (file));
            expectEquals (loaded.fcbTrackPage, 0);
            expectEquals (loaded.fcbScenePage, 1);
            expect (file.replaceWithText (R"({ "fcbTrackPage": 7, "fcbScenePage": -3 })"));
            AppSettings clamped;
            expect (clamped.load (file));
            file.deleteFile();
            expectEquals (clamped.fcbTrackPage, 1);
            expectEquals (clamped.fcbScenePage, 0);
            AppSettings defaults;
            expectEquals (defaults.fcbTrackPage, 0);   // both pages start on 1-4
            expectEquals (defaults.fcbScenePage, 0);
            Rig again (1000, 4, 0, 4);
            again.engine->setFcbPages ({ loaded.fcbTrackPage, loaded.fcbScenePage });
            expect (again.engine->fcbPages() == Engine::FcbPages { 0, 1 });
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("pedal A is the live track's fader: heel silent, halfway 0 dB, toe +12 dB, other tracks untouched");
        {
            Rig rig (1000, 4, 0, 4);
            auto& engine = *rig.engine;
            rig.post (Command::Type::Select, 1, 0);   // track 2 is live
            rig.block (1);
            fcbCc (rig, 27, 0);
            expectEquals (engine.trackParams (1).volume.load(), 0.0f);
            fcbCc (rig, 27, 64);
            expectWithinAbsoluteError (engine.trackParams (1).volume.load(), 1.0f, 0.03f);
            expectWithinAbsoluteError (engine.trackParams (1).volume.load(), VolumeLaw::faderToGain (64.0 / 127.0), 1.0e-5f);
            fcbCc (rig, 27, 127);
            expectWithinAbsoluteError (engine.trackParams (1).volume.load(), VolumeLaw::kMaxTrackGain, 1.0e-4f);
            fcbCc (rig, 27, 32);
            expectWithinAbsoluteError (engine.trackParams (1).volume.load(), VolumeLaw::faderToGain (32.0 / 127.0), 1.0e-5f);
            expectEquals (engine.trackParams (0).volume.load(), 1.0f);
            expectEquals (engine.trackParams (2).volume.load(), 1.0f);
            expectEquals (engine.getMasterVolume(), 1.0f);
            fcbCc (rig, 27, 100, 1);   // channel 1 is not the FCB
            expectWithinAbsoluteError (engine.trackParams (1).volume.load(), VolumeLaw::faderToGain (32.0 / 127.0), 1.0e-5f);

            fcbSwitch (rig, 3);   // switch 3 makes track 3 live: the pedal follows it
            fcbCc (rig, 27, 127);
            expectWithinAbsoluteError (engine.trackParams (2).volume.load(), VolumeLaw::kMaxTrackGain, 1.0e-4f);
            expectWithinAbsoluteError (engine.trackParams (1).volume.load(), VolumeLaw::faderToGain (32.0 / 127.0), 1.0e-5f);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("pedal B is the master volume with the master fader's law, and the switches work in LOOPER and PEDALBOARD");
        {
            Rig rig (1000, 4, 0, 4);
            auto& engine = *rig.engine;
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            for (const auto mode : { BoardMode::Loop, BoardMode::Pedalboard })
            {
                engine.setBoardMode (mode);
                fcbCc (rig, 7, 0);
                expectEquals (engine.getMasterVolume(), 0.0f);
                fcbCc (rig, 7, 64);
                expectWithinAbsoluteError (engine.getMasterVolume(), 1.0f, 0.03f);
                fcbCc (rig, 7, 127);
                expectWithinAbsoluteError (engine.getMasterVolume(), VolumeLaw::kMaxTrackGain, 1.0e-4f);
                expectEquals (engine.trackParams (0).volume.load(), 1.0f);

                const auto track = mode == BoardMode::Loop ? 1 : 2;   // switch 2 / 3: that track records in either mode
                fcbSwitch (rig, track);
                rig.run (20);
                expect (rig.state (track - 1, 0) == ClipState::Recording);
            }
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("FBV HOLD FUNCTION 2 in LOOPER toggles the scene switch; TAP's hold is still the tuner; PEDALBOARD TAP is Drive 1");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            const auto holdFunction2 = [&rig]
            {
                juce::MidiBuffer down, up;
                down.addEvent (juce::MidiMessage::controllerEvent (1, 21, 127), 0);
                up.addEvent (juce::MidiMessage::controllerEvent (1, 21, 0), 0);
                rig.block (1, &down);
                rig.run (650);
                rig.block (1, &up);
            };
            expect (engine.sceneSwitch() == SceneSwitch::LoopEnd);
            holdFunction2();
            expect (engine.sceneSwitch() == SceneSwitch::Immediate);
            expect (engine.fbv().mode() == BoardMode::Loop);   // the hold fired: no mode switch on the release
            fbvPress (rig, 32);   // a TAP stops / plays all now: the setting stays
            expect (engine.sceneSwitch() == SceneSwitch::Immediate);
            holdFunction2();   // and back
            expect (engine.sceneSwitch() == SceneSwitch::LoopEnd);
            Engine::UiRequest request;
            bool toggled = false, delay = false;
            while (engine.popUiRequest (request))
            {
                toggled = toggled || request.action == Action::ToggleSceneSwitch;
                delay = delay || request.action == Action::TapDelay;
            }
            expect (toggled && ! delay);

            {
                ProjectInfo project;
                BoardController controller { engine, project, juce::File() };
                juce::StringArray messages;
                controller.onStatus = [&messages] (const juce::String& m) { messages.add (m); };
                holdFunction2();
                controller.update();
                expect (engine.sceneSwitch() == SceneSwitch::Immediate);
                expect (messages.joinIntoString ("\n").contains ("Scenes: immediately"), messages.joinIntoString ("\n"));
                expectEquals (juce::String (sceneSwitchName (SceneSwitch::LoopEnd)), juce::String ("at loop end"));
            }

            juce::MidiBuffer down, up;   // a hold opens the tuner and leaves the setting alone
            down.addEvent (juce::MidiMessage::controllerEvent (1, 32, 127), 0);
            up.addEvent (juce::MidiMessage::controllerEvent (1, 32, 0), 0);
            rig.block (1, &down);
            rig.run (650);
            expect (engine.fbv().tunerActive());
            expect (engine.sceneSwitch() == SceneSwitch::Immediate);
            rig.block (1, &up);
            expect (engine.sceneSwitch() == SceneSwitch::Immediate);
            fbvPress (rig, 32);   // the next TAP closes the tuner
            expect (! engine.fbv().tunerActive());
            expect (engine.sceneSwitch() == SceneSwitch::Immediate);

            engine.setBoardMode (BoardMode::Pedalboard);   // PEDALBOARD TAP is its stompbox
            fbvPress (rig, 32);
            expect (engine.sceneSwitch() == SceneSwitch::Immediate);
            expectEquals (rig.callbackAllocations, 0LL);

            AppSettings saved;
            saved.sceneSwitch = engine.sceneSwitch();
            const auto file = juce::File::createTempFile (".json");
            expect (saved.save (file));
            AppSettings loaded;
            expect (loaded.load (file));
            file.deleteFile();
            expect (loaded.sceneSwitch == SceneSwitch::Immediate);
        }

        beginTest ("settings from earlier versions: TAP on its old LOOPER default takes the new one, an edited TAP stays");
        {
            MidiMapping mapping;
            const auto tapEntry = [&mapping] { return mapping.getEntry (mapping.findBoardEntry (BoardSlot::Tap)); };
            const auto entryJson = [] (const char* profile, const char* target)
            {
                return juce::JSON::parse (juce::String (R"({"profile":")") + profile + R"(","entries":[{"board":"tap","target":")" + target
                    + R"(","fxTarget":"stompSwitch","loopHold":"showTuner","fxHold":"showTuner","valid":true,"type":1,"channel":1,"number":52,"trigger":"press"}]})");
            };
            for (const auto* profile : { "loopmind-6", "loopmind-5", "loopmind-4", "loopmind-3" })
            {
                mapping.fromVar (entryJson (profile, "tapDelay"));   // through the scene switch (loopmind-7) to stop / play all (loopmind-9)
                expect (tapEntry().target == Target::action (Action::PlayStopAll), profile);
                expect (tapEntry().loopHold == Action::ShowTuner, profile);
                expect (tapEntry().targetFor (BoardMode::Pedalboard) == Target::action (Action::StompSwitch), profile);
                mapping.fromVar (entryJson (profile, "stopAll"));   // edited: stays
                expect (tapEntry().target == Target::action (Action::StopAll), profile);
            }
            mapping.fromVar (entryJson ("loopmind-7", "tapDelay"));   // this version's own file is not migrated again
            expect (tapEntry().target == Target::action (Action::TapDelay));
            expectEquals (mapping.toVar().getProperty ("profile", {}).toString(), juce::String ("loopmind-10"));

            // loopmind-8 (3.7.0): TAP still on the scene switch stops / plays all, HOLD FUNCTION 2 still
            // on stop / play all flips the scene switch; edited ones stay; PEDALBOARD is untouched
            mapping.fromVar (juce::JSON::parse (R"({"profile":"loopmind-8","entries":[
                {"board":"tap","target":"toggleSceneSwitch","fxTarget":"stompSwitch","loopHold":"showTuner","fxHold":"showTuner","valid":true,"type":1,"channel":1,"number":52},
                {"board":"function2","target":"toggleBoardMode","fxTarget":"toggleBoardMode","loopHold":"playStopAll","fxHold":"cycle","valid":true,"type":1,"channel":1,"number":53}]})"));
            const auto function2Entry = [&mapping] { return mapping.getEntry (mapping.findBoardEntry (BoardSlot::Function2)); };
            expect (tapEntry().target == Target::action (Action::PlayStopAll));
            expect (tapEntry().loopHold == Action::ShowTuner);
            expect (function2Entry().loopHold == Action::ToggleSceneSwitch);
            expect (function2Entry().target == Target::action (Action::ToggleBoardMode));
            expect (function2Entry().fxHold == Action::Cycle);
            mapping.fromVar (juce::JSON::parse (R"({"profile":"loopmind-8","entries":[
                {"board":"tap","target":"stopAll","fxTarget":"stompSwitch","loopHold":"showTuner","fxHold":"showTuner","valid":true,"type":1,"channel":1,"number":52},
                {"board":"function2","target":"toggleBoardMode","fxTarget":"toggleBoardMode","loopHold":"undo","fxHold":"cycle","valid":true,"type":1,"channel":1,"number":53}]})"));
            expect (tapEntry().target == Target::action (Action::StopAll));      // edited: kept
            expect (function2Entry().loopHold == Action::Undo);                  // edited: kept
            mapping.setTarget (mapping.findBoardEntry (BoardSlot::Tap), Target::action (Action::ToggleSceneSwitch), BoardMode::Loop);
            mapping.fromVar (mapping.toVar());   // set in loopmind-9: kept
            expect (tapEntry().target == Target::action (Action::ToggleSceneSwitch));

            MidiMapping fresh;   // no saved mapping: the built-in TAP
            MidiMatch hits[4];
            expectEquals (match (fresh, juce::MidiMessage::controllerEvent (1, 32, 127), hits), 1);
            expect (hits[0].target == Target::action (Action::PlayStopAll));
            expect (hits[0].mapping.holdFor (BoardMode::Loop) == Action::ShowTuner);
            expectEquals (match (fresh, juce::MidiMessage::controllerEvent (1, 32, 127), hits, BoardMode::Pedalboard), 1);
            expect (hits[0].target == Target::action (Action::StompSwitch));
        }
    }
};

Fcb1010ProfileTest fcb1010ProfileTest;
} // namespace
