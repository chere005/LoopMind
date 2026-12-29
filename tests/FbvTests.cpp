#include "TestRig.h"
#include <limits>
#include <set>
#include <tuple>
#include "midi/BoardKeys.h"
#include "midi/MidiDevices.h"
#include "midi/MidiDuplicateFilter.h"
#include "model/AppSettings.h"
#include "model/BoardController.h"
#include "model/PedalboardLayout.h"

namespace
{
using namespace lmtest;

int bindBoard (Engine& engine, BoardSlot slot, int cc, TriggerMode trigger = TriggerMode::Press)
{
    return engine.mapping().bind (defaultBoardTarget (slot, BoardMode::Loop),
                                 { MidiBinding::Type::CC, 1, (uint8_t) cc, trigger }, slot);
}

void ccAt (Rig& rig, int cc, int value, int sample = 0, int blockSize = 1)
{
    juce::MidiBuffer messages;
    messages.addEvent (juce::MidiMessage::controllerEvent (1, cc, value), sample);
    rig.block (blockSize, &messages);
}

class FbvPerformanceTest : public juce::UnitTest
{
public:
    FbvPerformanceTest() : juce::UnitTest ("FbvPerformance", "MIDI") {}

    void runTest() override
    {
        beginTest ("REVERB starts the click and A records and finishes the first tempo loop");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            // REVERB recalls a preset in the default layout: map it to the click for this test
            const auto click = engine.mapping().bind (Target::action (Action::ToggleMetronome), { MidiBinding::Type::CC, 1, 25, TriggerMode::Press },
                                                      BoardSlot::Reverb);
            engine.mapping().setHold (click, Action::Count, BoardMode::Loop);   // no preset hold: the click starts on the press
            bindBoard (engine, BoardSlot::A, 20);
            Command preset;
            preset.type = Command::Type::SetRecordingPreset;
            preset.track = (int) LoopMode::Tempo;
            preset.i64 = 4;
            preset.channels = 4;
            engine.post (preset);

            ccAt (rig, 25, 127);
            expect (engine.transport().running.load());
            expect (engine.transport().metronomeOn.load());
            ccAt (rig, 25, 0);
            rig.run (498);
            ccAt (rig, 20, 127);
            expect (rig.state (0, 0) == ClipState::ArmedRecord);
            ccAt (rig, 20, 0);
            rig.run (2001 - rig.clock);
            expect (rig.state (0, 0) == ClipState::Recording);
            rig.run (3900 - rig.clock);
            ccAt (rig, 20, 127);
            rig.run (4001 - rig.clock);
            expect (rig.state (0, 0) == ClipState::Playing);
            expectEquals ((int) rig.length (0, 0), 2000);
            ccAt (rig, 25, 127);
            expect (! engine.transport().metronomeOn.load());
            expect (engine.transport().running.load());
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("momentary press fires at the edge and its hold drops the unfinished take of the original scene at the record hold, set to 1000 ms (a press that started a recording)");
        {
            Rig rig (1000, 4);
            rig.sizes = { 13, 101, 33 };
            auto& engine = *rig.engine;
            engine.setRecordHoldSeconds (1.0);
            bindBoard (engine, BoardSlot::A, 20);
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);

            ccAt (rig, 20, 127, 13, 30);
            expect (rig.state (0, 0) == ClipState::Recording);
            expect (engine.fbv().pressed (BoardSlot::A));
            ccAt (rig, 20, 100); // another high value isn't another rising edge
            expect (rig.state (0, 0) == ClipState::Recording);
            expectEquals ((int) engine.fbv().presses (BoardSlot::A), 1);

            rig.post (Command::Type::Select, 1, 1);
            rig.run (613 - rig.clock + 50);
            expect (rig.state (0, 0) == ClipState::Recording, "600 ms is no hold for a press that started a take");
            rig.run (1013 - rig.clock - 1);
            expect (rig.state (0, 0) == ClipState::Recording);
            rig.block (1);
            expect (rig.state (0, 0) == ClipState::Empty);
            expectEquals (engine.transport().selectedScene.load(), 1);
            ccAt (rig, 20, 0);
            expect (! engine.fbv().pressed (BoardSlot::A));
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("only a press that starts a recording takes the record hold, set to 1000 ms: an armed take too; closing a take, a keyboard track button on a loop: 600 ms");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            engine.setRecordHoldSeconds (1.0);
            bindBoard (engine, BoardSlot::A, 20);
            bindBoard (engine, BoardSlot::B, 21);
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            rig.block (1);

            // A records; a later A closes the take: that press is no recording start, its hold is 600 ms
            ccAt (rig, 20, 127);
            ccAt (rig, 20, 0);
            rig.run (1500);
            ccAt (rig, 20, 127);
            const auto closedAt = rig.clock;
            expect (rig.state (0, 0) == ClipState::Playing);
            rig.run (closedAt + 590 - rig.clock);
            expect (rig.state (0, 0) == ClipState::Playing);
            rig.run (closedAt + 610 - rig.clock);
            expect (rig.state (0, 0) == ClipState::Empty, "the hold of a closing press: 600 ms");
            ccAt (rig, 20, 0);

            // with a loop playing (scene loop set), B on an empty slot arms until the loop's end:
            // still a recording start, and the take starts where it always did
            ccAt (rig, 20, 127);
            ccAt (rig, 20, 0);
            rig.run (400);
            ccAt (rig, 20, 127);
            ccAt (rig, 20, 0);
            rig.run (100);
            expect (rig.state (0, 0) == ClipState::Playing);
            const auto loop = rig.length (0, 0);
            ccAt (rig, 21, 127);
            const auto armedAt = rig.clock;
            expect (rig.state (1, 0) == ClipState::ArmedRecord || rig.state (1, 0) == ClipState::Recording);
            rig.run (armedAt + 700 - rig.clock);
            expect (rig.state (1, 0) != ClipState::Empty, "600 ms is no hold for a press that armed a take");
            rig.run (armedAt + 1010 - rig.clock);
            expect (rig.state (1, 0) == ClipState::Empty, "the hold drops the armed take at 1000 ms");
            ccAt (rig, 21, 0);
            expect (rig.state (0, 0) == ClipState::Playing && rig.length (0, 0) == loop);

            // the keyboard's (or computer keyboard's) track button: 1000 ms on an empty track, 600 ms on a loop
            Command button;
            button.type = Command::Type::TrackButton;
            button.track = 2;
            button.flag = true;
            engine.post (button);
            rig.block (1);
            const auto keyAt = rig.clock;
            expect (rig.state (2, 0) == ClipState::ArmedRecord || rig.state (2, 0) == ClipState::Recording);
            rig.run (keyAt + 700 - rig.clock);
            expect (rig.state (2, 0) != ClipState::Empty);
            rig.run (keyAt + 1010 - rig.clock);
            expect (rig.state (2, 0) == ClipState::Empty);
            button.flag = false;
            engine.post (button);
            rig.block (1);

            button.track = 0;   // the playing loop on track 1: MUTE press mode mutes it; a hold clears it at 600 ms
            button.flag = true;
            engine.post (button);
            rig.block (1);
            const auto loopKeyAt = rig.clock;
            rig.run (loopKeyAt + 610 - rig.clock);
            expect (rig.state (0, 0) == ClipState::Empty, "the hold of a press on a loop: 600 ms");
            button.flag = false;
            engine.post (button);
            rig.block (1);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("the record hold is a setting: 1.5 s by default, 0.6 to 3 s, on the board, the track buttons and the SONG pads; other presses hold 600 ms whatever it is");
        {
            const auto button = [] (Rig& rig, int track, bool down)
            {
                Command c;
                c.type = Command::Type::TrackButton;
                c.track = track;
                c.flag = down;
                rig.engine->post (c);
                rig.block (1);
            };
            for (const int hold : { 1500, 2500 })
            {
                const auto what = juce::String (hold) + " ms";
                Rig rig (1000, 4);
                auto& engine = *rig.engine;
                if (hold == 1500)
                    expectEquals (engine.recordHoldSeconds(), 1.5, "the default");
                else
                    engine.setRecordHoldSeconds (hold * 0.001);
                bindBoard (engine, BoardSlot::A, 20);
                rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);

                // the hold fires at the sample
                auto pressedAt = rig.clock;
                ccAt (rig, 20, 127);
                rig.run (pressedAt + hold - 1 - rig.clock);
                expect (rig.state (0, 0) == ClipState::Recording, what);
                rig.block (1);
                expect (rig.state (0, 0) == ClipState::Empty, what);
                ccAt (rig, 20, 0);
                rig.run (50);

                // the same for a keyboard's (or the computer keyboard's) track button
                pressedAt = rig.clock;
                button (rig, 1, true);
                rig.run (pressedAt + hold - 1 - rig.clock);
                expect (rig.state (1, 0) == ClipState::Recording, what);
                rig.block (1);
                expect (rig.state (1, 0) == ClipState::Empty, what);
                button (rig, 1, false);
                rig.run (50);

                // let go just before it: the take stays
                pressedAt = rig.clock;
                ccAt (rig, 20, 127);
                rig.run (pressedAt + hold - 1 - rig.clock);
                ccAt (rig, 20, 0);
                rig.run (500);
                expect (rig.state (0, 0) == ClipState::Recording, what);

                // SONG pads: the punch-in's hold reaches the message thread as late
                engine.setAppMode (AppMode::Song);
                Engine::SongPadEvent pad;
                for (const bool board : { true, false })
                {
                    pressedAt = rig.clock;
                    if (board) ccAt (rig, 20, 127);
                    else button (rig, 0, true);
                    expect (engine.pollSongPad (pad) && pad.kind == Engine::SongPadEvent::Kind::Press, what);
                    rig.run (pressedAt + hold - 1 - rig.clock);
                    expect (! engine.pollSongPad (pad), what);
                    rig.block (1);
                    expect (engine.pollSongPad (pad) && pad.kind == Engine::SongPadEvent::Kind::HoldUndo, what);
                    if (board) ccAt (rig, 20, 0);
                    else button (rig, 0, false);
                }
                expectEquals (rig.callbackAllocations, 0LL);
            }

            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            engine.setRecordHoldSeconds (0.1);
            expectEquals (engine.recordHoldSeconds(), 0.6);
            engine.setRecordHoldSeconds (std::numeric_limits<double>::quiet_NaN());
            expectEquals (engine.recordHoldSeconds(), 1.5);
            engine.setRecordHoldSeconds (99.0);
            expectEquals (engine.recordHoldSeconds(), 3.0);

            // the press that closes a take starts no recording: 600 ms
            bindBoard (engine, BoardSlot::A, 20);
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            ccAt (rig, 20, 127);
            ccAt (rig, 20, 0);
            rig.run (1500);
            const auto closedAt = rig.clock;
            ccAt (rig, 20, 127);
            rig.run (closedAt + 590 - rig.clock);
            expect (rig.state (0, 0) == ClipState::Playing);
            rig.run (closedAt + 610 - rig.clock);
            expect (rig.state (0, 0) == ClipState::Empty);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("releasing a momentary switch early and using a toggle cannot reset a clip");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            bindBoard (engine, BoardSlot::A, 20);
            bindBoard (engine, BoardSlot::B, 21, TriggerMode::AnyChange);
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            ccAt (rig, 20, 127);
            ccAt (rig, 20, 0);
            ccAt (rig, 21, 127);
            rig.run (800);
            expect (rig.state (0, 0) == ClipState::Recording);
            expect (rig.state (1, 0) == ClipState::Recording);
            expect (! engine.fbv().pressed (BoardSlot::B));
            ccAt (rig, 21, 0);   // the alternate CC value is another stomp
            expect (rig.state (1, 0) == ClipState::Playing);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("mode switches preserve audio, trigger each mode's mappings; a switch with a hold taps on release");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            bindBoard (engine, BoardSlot::A, 20);
            engine.mapping().bind (Target::action (Action::ToggleBoardMode), { MidiBinding::Type::CC, 1, 55, TriggerMode::Press },
                                   BoardSlot::Function2);
            ccAt (rig, 20, 127);
            ccAt (rig, 20, 0);
            ccAt (rig, 55, 127);
            expect (engine.fbv().mode() == BoardMode::Loop);   // FUNCTION 2 holds: its tap waits for the release
            ccAt (rig, 55, 0);
            expect (engine.fbv().mode() == BoardMode::Pedalboard);
            expect (rig.state (0, 0) == ClipState::Recording);
            Engine::UiRequest request;
            while (engine.popUiRequest (request)) {}
            ccAt (rig, 23, 127);   // BANK DOWN in PEDALBOARD: its stompbox (Auto-Funk) on the live track
            ccAt (rig, 23, 0);
            bool switched = false;
            while (engine.popUiRequest (request))
                switched = switched || (request.action == Action::StompSwitch && request.effect == (int) FxType::AutoFunk && request.instance == 0);
            expect (switched);
            expect (rig.state (0, 0) == ClipState::Recording);
            rig.run (600);
            ccAt (rig, 20, 127);
            ccAt (rig, 20, 0);
            expect (engine.fbv().mode() == BoardMode::Pedalboard);
            expect (rig.state (0, 0) == ClipState::Playing);
            ccAt (rig, 55, 127);
            ccAt (rig, 55, 0);
            expect (engine.fbv().mode() == BoardMode::Loop);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("TAP hold captures the monitored input, mutes monitoring, and the next TAP exits");
        {
            Rig rig (1000, 4);
            rig.source = [] (int64_t, int channel) { return channel == 0 ? 0.15f : 0.37f; };
            auto& engine = *rig.engine;
            engine.trackParams (0).inputChannel.store (1);
            engine.setBoardInput ({ 1, false });   // the guitar is on input 2: the board, its chain and the tuner listen there
            for (int track = 1; track < kMaxTracks; ++track)
                engine.trackParams (track).monitor.store (false);
            bindBoard (engine, BoardSlot::Tap, 24);
            ccAt (rig, 24, 127);
            rig.run (650);
            expect (engine.fbv().tunerActive());
            PitchTap::Chunk samples;
            const bool read = engine.tunerTap().pop (samples);
            expect (read);
            if (read)
            {
                expectEquals ((int) samples.revision, (int) engine.fbv().tunerRevision());
                expect (samples.count > 0);
                expectWithinAbsoluteError (samples.samples[0], 0.37f, 0.001f);
            }
            expectWithinAbsoluteError (rig.out[0][(size_t) rig.lastBlock - 1], 0.0f, 0.02f);
            ccAt (rig, 24, 0);
            ccAt (rig, 24, 127);
            expect (! engine.fbv().tunerActive());
            rig.run (800);
            expect (! engine.fbv().tunerActive());
            expectWithinAbsoluteError (rig.out[0][(size_t) rig.lastBlock - 1], 0.37f, 0.02f);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("mode-specific edits round trip; legacy board entries give way to the LoopMind profile");
        {
            MidiMapping source;
            const auto index = source.bind (Target::action (Action::StopTrack),
                                            { MidiBinding::Type::CC, 16, 127, TriggerMode::Press }, BoardSlot::A);
            source.setTarget (index, Target::action (Action::ToggleDelay), BoardMode::Pedalboard);
            source.setHold (index, Action::Count, BoardMode::Loop);
            source.setHold (index, Action::Undo, BoardMode::Pedalboard);

            MidiMapping restored;
            restored.fromVar (source.toVar());
            expect (source.getEntry (index).pack() == restored.getEntry (index).pack());
            expect (restored.getEntry (index).holdFor (BoardMode::Loop) == Action::Count);

            // the former settings format (a plain array): board slots learned for the two-mode
            // layout are dropped so the built-in profile takes over; generic mappings stay
            const auto legacy = juce::JSON::parse (R"([{"board":"function2","target":"redo","valid":true,"type":1,"channel":1,"number":22,"trigger":"press"},)"
                                                   R"({"board":"","target":"stopAll","valid":true,"type":1,"channel":2,"number":64,"trigger":"press"}])");
            restored.fromVar (legacy);
            expectEquals (restored.findBoardEntry (BoardSlot::Function2), -1);
            const auto function2 = restored.factoryEntry (BoardSlot::Function2);
            expect (function2.valid);
            expect (function2.targetFor (BoardMode::Loop) == Target::action (Action::ToggleBoardMode));
            expect (function2.holdFor (BoardMode::Loop) == Action::ToggleSceneSwitch);   // loopmind-9: LOOPER HOLD FUNCTION 2 = the scene switch
            expectEquals ((int) function2.binding.number, 21);
            const auto generic = restored.findTargetEntry (Target::action (Action::StopAll));
            expect (generic >= 0 && restored.getEntry (generic).valid);
            expect (restored.toVar().getProperty ("profile", {}).toString() == "loopmind-13");

            // loopmind-2 settings: switches still on the former built-in FUNCTION / BANK actions
            // move through the one-mode layout to the two-mode one; an edited one is kept
            const auto before = juce::JSON::parse (R"({"profile":"loopmind-2","entries":[)"
                R"({"board":"function1","target":"undo","fxTarget":"cycle","loopHold":"redo","fxHold":"undo","valid":true,"type":1,"channel":1,"number":40,"trigger":"press"},)"
                R"({"board":"function2","target":"playStopAll","fxTarget":"toggleBoardMode","loopHold":"toggleBoardOverlay","fxHold":"toggleBoardOverlay","valid":true,"type":1,"channel":1,"number":41,"trigger":"press"},)"
                R"({"board":"bankUp","target":"nextPresetBank","fxTarget":"nextPresetBank","loopHold":"","fxHold":"","valid":true,"type":1,"channel":1,"number":42,"trigger":"press"},)"
                R"({"board":"bankDown","target":"stopAll","fxTarget":"prevPresetBank","loopHold":"","fxHold":"","valid":true,"type":1,"channel":1,"number":43,"trigger":"press"}]})");
            restored.fromVar (before);
            const auto entry = [&restored] (BoardSlot slot) { return restored.getEntry (restored.findBoardEntry (slot)); };
            expect (entry (BoardSlot::Function1).target == Target::action (Action::AddTrack));
            expect (entry (BoardSlot::Function1).holdFor (BoardMode::Loop) == Action::Count);
            expect (entry (BoardSlot::Function1).targetFor (BoardMode::Pedalboard) == Target::action (Action::StompSwitch));
            expect (entry (BoardSlot::Function1).holdFor (BoardMode::Pedalboard) == Action::Count);
            expect (entry (BoardSlot::Function2).target == Target::action (Action::ToggleBoardMode));
            expect (entry (BoardSlot::Function2).holdFor (BoardMode::Loop) == Action::ToggleSceneSwitch);   // through the old default to the loopmind-9 one
            expect (entry (BoardSlot::Function2).holdFor (BoardMode::Pedalboard) == Action::Count);
            expect (entry (BoardSlot::BankUp).target == Target::action (Action::PageSwitchesUp));
            expect (entry (BoardSlot::BankUp).holdFor (BoardMode::Loop) == Action::ToggleSceneSwitch);   // loopmind-10: hold = the scene switch
            expect (entry (BoardSlot::BankUp).targetFor (BoardMode::Pedalboard) == Target::action (Action::StompSwitch));
            expect (entry (BoardSlot::BankUp).holdFor (BoardMode::Pedalboard) == Action::Count);
            expect (entry (BoardSlot::BankDown).target == Target::action (Action::StopAll));
            expect (entry (BoardSlot::BankDown).holdFor (BoardMode::Loop) == Action::Count);
            expect (entry (BoardSlot::BankDown).holdFor (BoardMode::Pedalboard) == Action::PrevPreset);

            // loopmind-3 (one-mode board): the same rule; an edited switch keeps its action
            const auto oneMode = juce::JSON::parse (R"({"profile":"loopmind-3","entries":[)"
                R"({"board":"stomp","target":"recallPreset1","fxTarget":"toggleDrive","loopHold":"","fxHold":"","valid":true,"type":1,"channel":1,"number":44,"trigger":"press"},)"
                R"({"board":"a","target":"stopAll","fxTarget":"recallPreset1","loopHold":"undoTrack1","fxHold":"","valid":true,"type":1,"channel":1,"number":45,"trigger":"press"},)"
                R"({"board":"bankDown","target":"prevPresetBank","fxTarget":"prevPresetBank","loopHold":"pageSwitchesDown","fxHold":"","valid":true,"type":1,"channel":1,"number":46,"trigger":"press"}]})");
            restored.fromVar (oneMode);
            expect (entry (BoardSlot::Stomp).target == Target::action (Action::StompSwitch));
            expect (entry (BoardSlot::Stomp).targetFor (BoardMode::Pedalboard) == Target::action (Action::StompSwitch));
            expect (entry (BoardSlot::A).target == Target::action (Action::StopAll));
            expect (entry (BoardSlot::A).targetFor (BoardMode::Pedalboard) == Target::action (Action::Cycle));
            expect (entry (BoardSlot::BankDown).target == Target::action (Action::PageSwitchesDown));
            expect (entry (BoardSlot::BankDown).holdFor (BoardMode::Loop) == Action::Redo);   // through MUTE / OVERDUB (loopmind-6) to redo (loopmind-10)
            expect (entry (BoardSlot::BankDown).holdFor (BoardMode::Pedalboard) == Action::PrevPreset);
            expect (restored.toVar().getProperty ("profile", {}).toString() == "loopmind-13");

            // loopmind-4 (LoopMind 1.1.0): learned switches still on the first PEDALBOARD layout's
            // press and hold (FUNCTION 1 records, HOLD FUNCTION 2 stops all, TAP delay time) take the
            // Logic layout; an edited PEDALBOARD action and the LOOPER actions stay
            const auto firstLayout = juce::JSON::parse (R"({"profile":"loopmind-4","entries":[)"
                R"({"board":"function1","target":"addTrack","fxTarget":"cycle","loopHold":"undo","fxHold":"undoLive","valid":true,"type":1,"channel":1,"number":50,"trigger":"press"},)"
                R"({"board":"function2","target":"toggleBoardMode","fxTarget":"toggleBoardMode","loopHold":"playStopAll","fxHold":"playStopAll","valid":true,"type":1,"channel":1,"number":51,"trigger":"press"},)"
                R"({"board":"tap","target":"tapDelay","fxTarget":"tapDelay","loopHold":"showTuner","fxHold":"showTuner","valid":true,"type":1,"channel":1,"number":52,"trigger":"press"},)"
                R"({"board":"a","target":"cycleTrack1","fxTarget":"stopAll","loopHold":"undoTrack1","fxHold":"","valid":true,"type":1,"channel":1,"number":53,"trigger":"press"}]})");
            restored.fromVar (firstLayout);
            expect (entry (BoardSlot::Function1).target == Target::action (Action::AddTrack));
            expect (entry (BoardSlot::Function1).holdFor (BoardMode::Loop) == Action::Count);
            expect (entry (BoardSlot::Function1).targetFor (BoardMode::Pedalboard) == Target::action (Action::StompSwitch));
            expect (entry (BoardSlot::Function1).holdFor (BoardMode::Pedalboard) == Action::Count);
            expect (entry (BoardSlot::Function2).targetFor (BoardMode::Pedalboard) == Target::action (Action::ToggleBoardMode));
            expect (entry (BoardSlot::Function2).holdFor (BoardMode::Loop) == Action::ToggleSceneSwitch);   // the old default: loopmind-9 swaps it with TAP
            expect (entry (BoardSlot::Function2).holdFor (BoardMode::Pedalboard) == Action::Count);
            expect (entry (BoardSlot::Tap).target == Target::action (Action::PlayStopAll));   // TAP delay -> scene switch (loopmind-7) -> stop / play all (loopmind-9)
            expect (entry (BoardSlot::Tap).targetFor (BoardMode::Pedalboard) == Target::action (Action::StompSwitch));
            expect (entry (BoardSlot::Tap).holdFor (BoardMode::Pedalboard) == Action::ShowTuner);
            expect (entry (BoardSlot::A).targetFor (BoardMode::Pedalboard) == Target::action (Action::StopAll));   // edited: kept
            expect (restored.toVar().getProperty ("profile", {}).toString() == "loopmind-13");

            // loopmind-4 (1.1.0) and loopmind-5 (Logic layout): BANK DOWN on its built-in page-down
            // tap gains the press-mode hold; an edited BANK DOWN keeps its own (no) hold
            for (const auto* profile : { "loopmind-4", "loopmind-5" })
            {
                const juce::String head = juce::String (R"({"profile":")") + profile + R"(","entries":[)";
                restored.fromVar (juce::JSON::parse (head
                    + R"({"board":"bankDown","target":"pageSwitchesDown","fxTarget":"stompSwitch","loopHold":"","fxHold":"prevPreset","valid":true,"type":1,"channel":1,"number":47,"trigger":"press"}]})"));
                expect (entry (BoardSlot::BankDown).holdFor (BoardMode::Loop) == Action::Redo, profile);   // the press-mode hold, then redo
                expect (entry (BoardSlot::BankDown).holdFor (BoardMode::Pedalboard) == Action::PrevPreset, profile);
                expect (restored.toVar().getProperty ("profile", {}).toString() == "loopmind-13");
                restored.fromVar (juce::JSON::parse (head
                    + R"({"board":"bankDown","target":"stopAll","fxTarget":"stompSwitch","loopHold":"","fxHold":"prevPreset","valid":true,"type":1,"channel":1,"number":47,"trigger":"press"}]})"));
                expect (entry (BoardSlot::BankDown).holdFor (BoardMode::Loop) == Action::Count, profile);
                restored.fromVar (restored.toVar());   // loopmind-6 keeps "no hold" as it is
                expect (entry (BoardSlot::BankDown).holdFor (BoardMode::Loop) == Action::Count, profile);
            }

            // loopmind-5: the Logic layout is not migrated again (an edited PEDALBOARD FUNCTION 1 stays)
            restored.fromVar (juce::JSON::parse (R"({"profile":"loopmind-5","entries":[)"
                R"({"board":"function1","target":"addTrack","fxTarget":"cycle","loopHold":"undo","fxHold":"undoLive","valid":true,"type":1,"channel":1,"number":50,"trigger":"press"}]})"));
            expect (entry (BoardSlot::Function1).targetFor (BoardMode::Pedalboard) == Target::action (Action::Cycle));
        }

        beginTest ("duplicate ports: names of one device's ports reduce to the device");
        {
            expectEquals (MidiDuplicateFilter::deviceOf ("MIDIIN2 (FBV Shortboard Mk II)"), juce::String ("FBV Shortboard Mk II"));
            expectEquals (MidiDuplicateFilter::deviceOf ("MIDIIN4 (FBV Shortboard Mk II)"), juce::String ("FBV Shortboard Mk II"));
            expectEquals (MidiDuplicateFilter::deviceOf ("FBV Shortboard Mk II"), juce::String ("FBV Shortboard Mk II"));
            expectEquals (MidiDuplicateFilter::deviceOf ("FBV Shortboard Mk II Port 3"), juce::String ("FBV Shortboard Mk II"));
            expectEquals (MidiDuplicateFilter::deviceOf ("FBV Shortboard Mk II MIDI 1"), juce::String ("FBV Shortboard Mk II"));
            expectEquals (MidiDuplicateFilter::deviceOf ("Focusrite USB MIDI"), juce::String ("Focusrite USB"));
            // every port of one controller is one device, whatever role the port has
            const auto minilab = MidiDuplicateFilter::deviceOf ("MiniLab37 MIDI");
            expectEquals (minilab, juce::String ("MiniLab37"));
            expectEquals (MidiDuplicateFilter::deviceOf ("MiniLab37 DAW"), minilab);
            expectEquals (MidiDuplicateFilter::deviceOf ("MIDIIN2 (MiniLab37 MIDI)"), minilab);
            expectEquals (MidiDuplicateFilter::deviceOf ("MIDIIN2 (MiniLab37 DAW)"), minilab);
            const auto minilab3 = MidiDuplicateFilter::deviceOf ("Minilab3 MIDI");
            expectEquals (minilab3, juce::String ("Minilab3"));
            for (const auto* port : { "Minilab3 MCU/HUI", "Minilab3 ALV", "Minilab3 DIN THRU" })
                expectEquals (MidiDuplicateFilter::deviceOf (port), minilab3, port);
            expectEquals (MidiDuplicateFilter::deviceOf ("minilab3 MIDI"), juce::String ("minilab3"));
            expectEquals (MidiDuplicateFilter::deviceOf ("Oxygen 49 MKV"), juce::String ("Oxygen 49 MKV"));
            expectEquals (MidiDuplicateFilter::deviceOf ("MIDIIN2 (Oxygen 49 MKV)"), juce::String ("Oxygen 49 MKV"));
            expectEquals (MidiDuplicateFilter::deviceOf ("MIDIIN (odd)"), juce::String ("MIDIIN (odd)"));
        }

        beginTest ("duplicate ports: one copy per message, repeats and other devices pass");
        {
            MidiDuplicateFilter filter;
            const uint8_t press[] { 0xb0, 20, 127 }, release[] { 0xb0, 20, 0 };
            const juce::String fbv1 ("FBV Shortboard Mk II"), fbv2 ("MIDIIN2 (FBV Shortboard Mk II)"),
                               fbv3 ("MIDIIN3 (FBV Shortboard Mk II)"), focusrite ("Focusrite USB MIDI");

            expect (filter.accept ("id1", fbv1, press, 3, 1000.0));
            expect (! filter.accept ("id2", fbv2, press, 3, 1000.4));      // echo on port 2
            expect (! filter.accept ("id3", fbv3, press, 3, 1002.0));      // and on port 3
            expect (filter.accept ("focus", focusrite, press, 3, 1000.5)); // another device
            expect (filter.accept ("id1", fbv1, press, 3, 1003.0));        // the same port repeating is real
            expect (filter.accept ("id1", fbv1, release, 3, 1100.0));
            expect (! filter.accept ("id2", fbv2, release, 3, 1101.0));
            expect (filter.accept ("id2", fbv2, press, 3, 1300.0));        // long after: a new press
            const uint8_t mmc[] { 0xf0, 0x7f, 0x7f, 0x06, 0x02, 0xf7 };
            expect (filter.accept ("id1", fbv1, mmc, 6, 2000.0));
            expect (! filter.accept ("id4", "MIDIIN4 (FBV Shortboard Mk II)", mmc, 6, 2001.0));
        }

        beginTest ("duplicate ports: a toggle switch echoed on two ports still fires once");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            bindBoard (engine, BoardSlot::A, 20, TriggerMode::AnyChange);
            const auto generic = engine.mapping().bind (Target::action (Action::ToggleMetronome),
                                                        { MidiBinding::Type::CC, 1, 30, TriggerMode::Press });
            expect (generic >= 0);
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            MidiDuplicateFilter filter;
            double now = 0.0;
            const auto deliver = [&] (int cc, int value)
            {
                const uint8_t m[] { 0xb0, (uint8_t) cc, (uint8_t) value };
                for (const auto* port : { "FBV Shortboard Mk II", "MIDIIN2 (FBV Shortboard Mk II)" })
                    if (filter.accept (port, port, m, 3, now))
                        engine.pushMidi (m, 3);
                now += 0.3;
                rig.block (1);
            };

            deliver (20, 127);
            expect (rig.state (0, 0) == ClipState::Recording);
            rig.run (500);
            now += 500.0;
            deliver (20, 0);
            expect (rig.state (0, 0) == ClipState::Playing);
            expectEquals ((int) engine.fbv().presses (BoardSlot::A), 2);

            deliver (30, 127);   // generic momentary mapping: press fires, echo dropped
            expect (engine.transport().metronomeOn.load());
            deliver (30, 0);
            expect (engine.transport().metronomeOn.load());
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("press / release: momentary 127 then 0 is one action, holds need the press held");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            bindBoard (engine, BoardSlot::B, 21);
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            ccAt (rig, 21, 127);
            ccAt (rig, 21, 127);   // a repeated press value (or an unfiltered echo) is not another press
            expect (rig.state (1, 0) == ClipState::Recording);
            rig.run (200);
            ccAt (rig, 21, 0);
            ccAt (rig, 21, 0);
            rig.run (1000);        // released before 600 ms: no hold, the take keeps recording
            expect (rig.state (1, 0) == ClipState::Recording);
            expectEquals ((int) engine.fbv().presses (BoardSlot::B), 1);
            ccAt (rig, 21, 127);
            expect (rig.state (1, 0) == ClipState::Playing);
            ccAt (rig, 21, 0);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("MMC switches (Line 6 FBV-Default preset) learn and fire, also through the queue");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            const auto entry = engine.mapping().prepareEntry (defaultBoardTarget (BoardSlot::C, BoardMode::Loop), BoardSlot::C);
            engine.beginLearn (entry, true);
            const uint8_t play[] { 0xf0, 0x7f, 0x7f, 0x06, 0x02, 0xf7 };
            engine.pushMidi (play, 6);
            rig.block (1);
            expect (! engine.isLearning());
            const auto learned = engine.mapping().getEntry (entry);
            expect (learned.valid && learned.binding.type == MidiBinding::Type::Mmc);
            expectEquals ((int) learned.binding.number, 2);
            expectEquals (learned.binding.describe(), juce::String ("MMC Play"));
            expect (rig.state (2, 0) == ClipState::Empty);   // learning never fires the action

            engine.pushMidi (play, 6);
            rig.block (1);
            expect (rig.state (2, 0) == ClipState::Recording);
            rig.run (500);

            juce::MidiBuffer timed;
            timed.addEvent (play, 6, 0);
            rig.block (1, &timed);
            expect (rig.state (2, 0) == ClipState::Playing);

            const uint8_t stop[] { 0xf0, 0x7f, 0x7f, 0x06, 0x01, 0xf7 }, other[] { 0xf0, 0x43, 0x10, 0x4c, 0x00, 0xf7 };
            engine.pushMidi (stop, 6);   // a different MMC command is a different control
            engine.pushMidi (other, 6);  // non-MMC SysEx is ignored
            rig.block (1);
            expect (rig.state (2, 0) == ClipState::Playing);

            MidiMapping restored;
            restored.fromVar (engine.mapping().toVar());
            expect (restored.getEntry (restored.findBoardEntry (BoardSlot::C)).pack() == engine.mapping().getEntry (entry).pack());
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("first run: no wizard; only messages the profile does not know give a status hint");
        {
            MidiMapping mapping;   // nothing learned: the built-in LoopMind profile answers
            const juce::String fbv ("MIDIIN2 (FBV Shortboard Mk II)");
            const uint8_t a[] { 0xb0, 28, 127 }, otherChannel[] { 0xb1, 28, 127 }, unknownCc[] { 0xb0, 90, 127 };
            const uint8_t mmcPlay[] { 0xf0, 0x7f, 0x7f, 0x06, 0x02, 0xf7 };
            expect (mapping.isMapped (a, 3));
            expect (fbvPresetHint (fbv, a, 3, mapping).isEmpty());
            expect (fbvPresetHint (fbv, mmcPlay, 6, mapping) == fbvPresetHintText());   // FBV-Default preset
            expect (fbvPresetHint (fbv, otherChannel, 3, mapping).isNotEmpty());
            expect (fbvPresetHint (fbv, unknownCc, 3, mapping).isNotEmpty());
            expect (fbvPresetHint ("Focusrite USB MIDI", mmcPlay, 6, mapping).isEmpty());   // not the board
            expect (fbvPresetHintText().contains ("load LoopMind.fbv in FBV Control"));

            // a learned MMC switch is mapped: no hint
            mapping.bind (defaultBoardTarget (BoardSlot::A, BoardMode::Loop), { MidiBinding::Type::Mmc, 1, 2, TriggerMode::Press }, BoardSlot::A);
            expect (fbvPresetHint (fbv, mmcPlay, 6, mapping).isEmpty());

            // the app no longer opens the learn wizard by itself
            const auto source = juce::File (LOOPMIND_SOURCE_DIR).getChildFile ("src/ui/MainComponent.cpp");
            expect (source.existsAsFile());
            const auto text = source.loadFileAsString();
            expect (! text.contains ("startBoardWizard"));
            expect (! text.contains ("offerBoardSetup"));
            expect (text.contains ("fbvPresetHintText"));
        }

        beginTest ("closing the wizard early keeps captured switches and restores unreached ones");
        {
            MidiMapping mapping;
            const auto cc = [] (int n) { return MidiBinding { MidiBinding::Type::CC, 1, (uint8_t) n, TriggerMode::Press }; };
            mapping.bind (Target::action (Action::StopAll), cc (10), BoardSlot::BankUp);
            mapping.bind (Target::action (Action::StopAll), cc (11), BoardSlot::BankDown);
            mapping.bind (Target::action (Action::StopAll), cc (12), BoardSlot::Function1);
            mapping.bind (Target::action (Action::StopAll), cc (13), BoardSlot::Function2);
            const auto before = mapping.snapshot();

            // the wizard invalidates every board slot, then the user captures BANK UP on a
            // new CC, skips BANK DOWN, captures FUNCTION 1 on FUNCTION 2's old CC and closes
            // the window while it asks for FUNCTION 2
            for (int i = 0; i < MidiMapping::kMaxEntries; ++i)
                if (mapping.getEntry (i).used)
                    mapping.updateEntry (i, [] (MappingEntry& e) { e.valid = false; });
            mapping.bind (defaultBoardTarget (BoardSlot::BankUp, BoardMode::Loop), cc (40), BoardSlot::BankUp);
            mapping.bind (defaultBoardTarget (BoardSlot::Function1, BoardMode::Loop), cc (13), BoardSlot::Function1);
            mapping.closeBoardWizardEarly (before, BoardSlot::Function2);

            const auto get = [&mapping] (BoardSlot s) { return mapping.getEntry (mapping.findBoardEntry (s)); };
            expect (get (BoardSlot::BankUp).valid);
            expectEquals ((int) get (BoardSlot::BankUp).binding.number, 40);
            expect (get (BoardSlot::BankUp).target == defaultBoardTarget (BoardSlot::BankUp, BoardMode::Loop));
            expect (! get (BoardSlot::BankDown).valid);                 // skipped
            expectEquals ((int) get (BoardSlot::Function1).binding.number, 13);
            expect (! get (BoardSlot::Function2).valid);                // its old CC now belongs to FUNCTION 1
            expect (mapping.hasBoardBindings());

            // not reached at all: the old binding (and its custom action) comes back
            MidiMapping untouched;
            untouched.bind (Target::action (Action::StopAll), cc (11), BoardSlot::Reverb);
            const auto saved = untouched.snapshot();
            untouched.updateEntry (untouched.findBoardEntry (BoardSlot::Reverb), [] (MappingEntry& e) { e.valid = false; });
            untouched.closeBoardWizardEarly (saved, BoardSlot::BankUp);
            expect (untouched.getEntry (untouched.findBoardEntry (BoardSlot::Reverb)).pack()
                    == MappingEntry::unpack (saved[(size_t) untouched.findBoardEntry (BoardSlot::Reverb)]).pack());
        }
    }
};

FbvPerformanceTest fbvPerformanceTest;
} // namespace

namespace
{
using namespace lmtest;

void press (Rig& rig, int cc)
{
    ccAt (rig, cc, 127);
    ccAt (rig, cc, 0);
}

/** Preset n (1..4) of the FX bank on the live track, as a user-mapped switch would recall it. */
void recallPreset (Rig& rig, int n)
{
    rig.engine->postAction ((Action) ((int) Action::RecallPreset1 + n - 1));
    rig.block (1);
}

/** The one-mode layout with the built-in LoopMind profile: no learned mapping anywhere. */
class FbvOneModeTest : public juce::UnitTest
{
public:
    FbvOneModeTest() : juce::UnitTest ("FbvOneMode", "MIDI") {}

    void runTest() override
    {
        beginTest ("action and continuous ids are append-only");
        {
            expectEquals ((int) Action::DuplicateTrack, 42);
            expectEquals ((int) Action::UndoTrack1, 43);
            expectEquals ((int) Action::PlayStopAll, 47);
            expectEquals ((int) Action::TogglePedalMode, 48);
            expectEquals ((int) Action::AddTrack, 49);
            expectEquals ((int) Action::PageSwitchesDown, 52);
            expectEquals ((int) Action::StompSwitch, 53);
            expectEquals ((int) Action::UndoLive, 54);
            expectEquals ((int) Action::NextPreset, 55);
            expectEquals ((int) Action::PrevPreset, 56);
            expectEquals ((int) Action::AimPedalWah, 57);
            expectEquals ((int) Action::AimPedalDelayTime, 60);
            expectEquals ((int) Action::TogglePressMode, 61);
            expectEquals ((int) Action::NextInstrument, 62);
            expectEquals ((int) Action::PrevInstrument, 63);
            expectEquals ((int) Action::NextTrackOrNew, 64);
            expectEquals ((int) Action::FcbTrack1, 65);
            expectEquals ((int) Action::ToggleFcbScenePage, 74);
            expectEquals ((int) Action::ToggleSceneSwitch, 75);
            expectEquals ((int) Action::PagePreset1, 76);
            expectEquals ((int) Action::ToggleSongLoop, 80);
            expectEquals (kNumActions, 81);
            expectEquals ((int) Continuous::LiveTrackFader, 7);
            expectEquals ((int) Continuous::MasterFader, 8);
            expectEquals (juce::String (actionId (Action::ToggleSceneSwitch)), juce::String ("toggleSceneSwitch"));
            expectEquals (juce::String (continuousId (Continuous::MasterFader)), juce::String ("masterFader"));
            expectEquals (juce::String (actionId (Action::AimPedalGain)), juce::String ("aimPedalGain"));
            expect (aimAction (PedalAim::Whammy) == Action::AimPedalWhammy && aimOf (Action::AimPedalDelayTime) == PedalAim::DelayTime);
            expectEquals (BoardStomps::kPedalBase, 20);
            expectEquals (BoardStomps::id (BoardStomps::pedalCode (PedalAim::Gain)), juce::String ("pedalGain"));
            expectEquals (BoardStomps::fromId ("pedalDelayTime"), BoardStomps::pedalCode (PedalAim::DelayTime));
            expectEquals (juce::String (actionId (Action::TogglePressMode)), juce::String ("togglePressMode"));
            expectEquals (juce::String (actionId (Action::StompSwitch)), juce::String ("stompSwitch"));
            expectEquals (juce::String (actionId (Action::PrevPreset)), juce::String ("prevPreset"));
            expectEquals (juce::String (actionId (Action::ToggleSwitchMode)), juce::String ("toggleSwitchMode"));
            expectEquals ((int) Continuous::FxExpression, 5);
            expectEquals ((int) Continuous::LivePedal, 6);
            expectEquals (juce::String (actionId (Action::UndoTrack4)), juce::String ("undoTrack4"));
            expectEquals (juce::String (actionId (Action::PlayStopAll)), juce::String ("playStopAll"));
            expectEquals (juce::String (continuousId (Continuous::LivePedal)), juce::String ("livePedal"));
            expectEquals ((int) BoardSlot::ExpressionPedal2, 15);
            expectEquals ((int) BoardSlot::ExpressionJack, 16);
        }

        beginTest ("the factory profile maps CC20-36 on channel 1 to the board with no saved mappings");
        {
            const std::pair<BoardSlot, int> spec[] {
                { BoardSlot::Function1, 20 }, { BoardSlot::Function2, 21 }, { BoardSlot::BankUp, 22 },
                { BoardSlot::BankDown, 23 }, { BoardSlot::Stomp, 24 }, { BoardSlot::Modulation, 25 },
                { BoardSlot::Delay, 26 }, { BoardSlot::Reverb, 27 }, { BoardSlot::A, 28 }, { BoardSlot::B, 29 },
                { BoardSlot::C, 30 }, { BoardSlot::D, 31 }, { BoardSlot::Tap, 32 }, { BoardSlot::ToeSwitch, 33 },
                { BoardSlot::ExpressionPedal, 34 }, { BoardSlot::ExpressionPedal2, 35 }, { BoardSlot::ExpressionJack, 36 },
            };
            expectEquals ((int) std::size (spec), kNumBoardSlots);

            MidiMapping mapping;
            mapping.fromVar (juce::JSON::parse ("[]"));   // saved settings with no mappings
            for (const auto& [slot, cc] : spec)
            {
                expectEquals ((int) FbvLoopMindProfile::ccFor (slot), cc);
                const uint8_t on[] { 0xb0, (uint8_t) cc, 127 }, off[] { 0xb0, (uint8_t) cc, 0 }, ch2[] { 0xb1, (uint8_t) cc, 127 };
                MidiMatch hits[4];
                expectEquals (mapping.match (on, 3, hits, 4, BoardMode::Loop), 1);
                expect (hits[0].mapping.boardSlot == slot);
                expect (hits[0].target == defaultBoardTarget (slot, BoardMode::Loop));
                expectEquals (hits[0].entry, MidiMapping::kFactoryBase + (int) slot);
                expect (mapping.getEntry (hits[0].entry).valid);
                expect (hits[0].mapping.binding.mode == TriggerMode::Press);
                expect (! hits[0].released);
                const bool pedal = boardSlotInfo (slot).continuous;
                expect (hits[0].mapping.supportsHold() == ! pedal);
                expectEquals (mapping.match (off, 3, hits, 4, BoardMode::Loop), 1);
                expect (hits[0].released == ! pedal);
                // channel 2 is the FCB1010's: its pedal A (CC 27) is the one CC both boards use
                expectEquals (mapping.match (ch2, 3, hits, 4, BoardMode::Loop), cc == Fcb1010Profile::kPedalACc ? 1 : 0);
                if (cc == Fcb1010Profile::kPedalACc)
                    expect (hits[0].target == Target::continuous (Continuous::LiveTrackFader));
            }
            // nothing of the profile is saved: it is built in
            const auto saved = mapping.toVar();
            expectEquals (saved.getProperty ("entries", {}).size(), 0);

            // the one-mode layout
            expect (defaultBoardTarget (BoardSlot::A, BoardMode::Loop) == Target::action (Action::CycleTrack1));
            expect (defaultBoardTarget (BoardSlot::D, BoardMode::Loop) == Target::action (Action::CycleTrack4));
            expect (defaultBoardHold (BoardSlot::A, BoardMode::Loop) == Action::UndoTrack1);
            expect (defaultBoardHold (BoardSlot::D, BoardMode::Loop) == Action::UndoTrack4);
            expect (defaultBoardTarget (BoardSlot::Stomp, BoardMode::Loop) == Target::action (Action::StompSwitch));
            expect (defaultBoardTarget (BoardSlot::Reverb, BoardMode::Loop) == Target::action (Action::StompSwitch));
            // HOLD STOMP / MODULATION / DELAY / REVERB: preset 1-4 of the page, in both modes
            for (auto mode : { BoardMode::Loop, BoardMode::Pedalboard })
            {
                expect (defaultBoardHold (BoardSlot::Stomp, mode) == Action::PagePreset1);
                expect (defaultBoardHold (BoardSlot::Modulation, mode) == Action::PagePreset2);
                expect (defaultBoardHold (BoardSlot::Delay, mode) == Action::PagePreset3);
                expect (defaultBoardHold (BoardSlot::Reverb, mode) == Action::PagePreset4);
            }
            expect (tapWaitsForRelease (Action::PagePreset1) && tapWaitsForRelease (Action::PagePreset4));
            expect (defaultBoardTarget (BoardSlot::BankUp, BoardMode::Loop) == Target::action (Action::PageSwitchesUp));
            expect (defaultBoardTarget (BoardSlot::BankDown, BoardMode::Loop) == Target::action (Action::PageSwitchesDown));
            // 5.1.0: HOLD BANK UP = the scene switch (as HOLD FUNCTION 2), HOLD BANK DOWN = redo
            expect (defaultBoardHold (BoardSlot::BankUp, BoardMode::Loop) == Action::ToggleSceneSwitch);
            expect (defaultBoardHold (BoardSlot::BankDown, BoardMode::Loop) == Action::Redo);
            expect (tapWaitsForRelease (Action::ToggleSceneSwitch) && tapWaitsForRelease (Action::Redo));   // a hold never pages too
            expect (defaultBoardTarget (BoardSlot::Function1, BoardMode::Loop) == Target::action (Action::AddTrack));
            expect (defaultBoardHold (BoardSlot::Function1, BoardMode::Loop) == Action::Count);
            expect (defaultBoardTarget (BoardSlot::Function2, BoardMode::Loop) == Target::action (Action::ToggleBoardMode));
            expect (defaultBoardHold (BoardSlot::Function2, BoardMode::Loop) == Action::ToggleSceneSwitch);

            // the PEDALBOARD (Logic) layout: every switch but FUNCTION 2 a stompbox or pedal target;
            // A records and holds to undo, BANK DOWN holds for previous preset, TAP holds the tuner
            expectEquals ((int) BoardStomps::kPedalboardSlots.size(), 12);
            for (auto slot : BoardStomps::kPedalboardSlots)
            {
                expect (defaultBoardTarget (slot, BoardMode::Pedalboard) == Target::action (slot == BoardSlot::A ? Action::Cycle : Action::StompSwitch));
                expect (BoardStomps::isStompSlot (BoardMode::Pedalboard, slot));
            }
            expect (! BoardStomps::isStompSlot (BoardMode::Pedalboard, BoardSlot::Function2));
            expect (defaultBoardTarget (BoardSlot::Function1, BoardMode::Pedalboard) == Target::action (Action::StompSwitch));
            expect (defaultBoardHold (BoardSlot::Function1, BoardMode::Pedalboard) == Action::Count);
            expect (defaultBoardTarget (BoardSlot::Function2, BoardMode::Pedalboard) == Target::action (Action::ToggleBoardMode));
            expect (defaultBoardHold (BoardSlot::Function2, BoardMode::Pedalboard) == Action::Count);
            expect (defaultBoardHold (BoardSlot::BankUp, BoardMode::Pedalboard) == Action::Count);
            expect (defaultBoardHold (BoardSlot::BankDown, BoardMode::Pedalboard) == Action::PrevPreset);
            expect (defaultBoardHold (BoardSlot::A, BoardMode::Pedalboard) == Action::UndoLive);
            for (auto slot : { BoardSlot::B, BoardSlot::C, BoardSlot::D })
                expect (defaultBoardHold (slot, BoardMode::Pedalboard) == Action::Count);
            expect (defaultBoardTarget (BoardSlot::Tap, BoardMode::Pedalboard) == Target::action (Action::StompSwitch));
            expect (defaultBoardHold (BoardSlot::Tap, BoardMode::Pedalboard) == Action::ShowTuner);
            expect (defaultBoardTarget (BoardSlot::ExpressionPedal, BoardMode::Pedalboard) == Target::continuous (Continuous::LivePedal));
            expect (tapWaitsForRelease (Action::PlayStopAll) && ! tapWaitsForRelease (Action::UndoLive));
            expect (tapWaitsForRelease (Action::ToggleSwitchMode) && tapWaitsForRelease (Action::Undo));
            expect (! tapWaitsForRelease (Action::UndoTrack1) && ! tapWaitsForRelease (Action::ShowTuner)
                    && ! tapWaitsForRelease (Action::Count));
            expect (defaultBoardTarget (BoardSlot::Tap, BoardMode::Loop) == Target::action (Action::PlayStopAll));   // LOOPER TAP = stop / play all (3.8.0)
            expect (defaultBoardHold (BoardSlot::Function2, BoardMode::Loop) == Action::ToggleSceneSwitch);   // LOOPER HOLD FUNCTION 2 = the scene switch
            expect (defaultBoardHold (BoardSlot::Tap, BoardMode::Loop) == Action::ShowTuner);
            expect (defaultBoardTarget (BoardSlot::ToeSwitch, BoardMode::Loop) == Target::action (Action::TogglePedalMode));
            expect (defaultBoardTarget (BoardSlot::ExpressionPedal, BoardMode::Loop) == Target::continuous (Continuous::LivePedal));
            expect (defaultBoardTarget (BoardSlot::ExpressionJack, BoardMode::Loop) == Target::continuous (Continuous::SelectedTrackVolume));
            for (int s = 0; s < kNumBoardSlots; ++s)
                for (auto mode : { BoardMode::Loop, BoardMode::Pedalboard })
                    expect ((defaultBoardTarget ((BoardSlot) s, mode) == Target::action (Action::ToggleBoardMode))
                            == ((BoardSlot) s == BoardSlot::Function2));
        }

        beginTest ("learned bindings and edited actions override the profile slot by slot");
        {
            MidiMapping mapping;
            const auto cc = [] (int n) { return MidiBinding { MidiBinding::Type::CC, 1, (uint8_t) n, TriggerMode::Press }; };
            const uint8_t a[] { 0xb0, 28, 127 }, learned[] { 0xb0, 50, 127 }, stomp[] { 0xb0, 24, 127 }, b[] { 0xb0, 29, 127 };
            MidiMatch hits[4];

            mapping.bind (defaultBoardTarget (BoardSlot::A, BoardMode::Loop), cc (50), BoardSlot::A);
            expect (! mapping.factoryEntry (BoardSlot::A).valid);
            expectEquals (mapping.match (a, 3, hits, 4, BoardMode::Loop), 0);
            expectEquals (mapping.match (learned, 3, hits, 4, BoardMode::Loop), 1);
            expect (hits[0].mapping.boardSlot == BoardSlot::A);

            // a generic mapping on STOMP's CC takes that CC over
            mapping.bind (Target::action (Action::StopAll), cc (24));
            expectEquals (mapping.match (stomp, 3, hits, 4, BoardMode::Loop), 1);
            expect (hits[0].mapping.boardSlot == BoardSlot::None);
            expect (hits[0].target == Target::action (Action::StopAll));

            // an action edited in the MIDI panel, with no binding learned, keeps the built-in CC
            const auto entry = mapping.prepareEntry (defaultBoardTarget (BoardSlot::B, BoardMode::Loop), BoardSlot::B);
            mapping.setTarget (entry, Target::action (Action::LaunchScene));
            expectEquals (mapping.match (b, 3, hits, 4, BoardMode::Loop), 1);
            expect (hits[0].target == Target::action (Action::LaunchScene));
            expect (hits[0].mapping.boardSlot == BoardSlot::B);
            expect (mapping.slotHasBinding (BoardSlot::B));

            MidiMapping restored;
            restored.fromVar (mapping.toVar());
            expectEquals (restored.match (b, 3, hits, 4, BoardMode::Loop), 1);
            expect (hits[0].target == Target::action (Action::LaunchScene));
        }

        beginTest ("press mode OVERDUB (1.1.0): A cycles record / play / overdub / play, and A-D choose the live track");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            engine.setPressMode (PressMode::Overdub);
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            press (rig, 28);
            expect (rig.state (0, 0) == ClipState::Recording);
            expectEquals (engine.transport().selectedTrack.load(), 0);
            rig.run (400);
            press (rig, 28);
            expect (rig.state (0, 0) == ClipState::Playing);
            press (rig, 28);
            expect (rig.state (0, 0) == ClipState::Overdubbing);
            rig.run (300);
            press (rig, 28);
            expect (rig.state (0, 0) == ClipState::Playing);   // the layer is kept
            expectEquals (rig.slot (0, 0).layerCount.load(), 2);

            press (rig, 29);
            expect (rig.state (1, 0) == ClipState::Recording);
            expectEquals (engine.transport().selectedTrack.load(), 1);
            expect (rig.state (0, 0) == ClipState::Playing);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("press mode OVERDUB (1.1.0): holding A undoes the last layer even though its press started an overdub, then clears");
        {
            Rig rig (1000, 4);
            rig.engine->setPressMode (PressMode::Overdub);
            rig.sizes = { 64, 13, 101 };
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            press (rig, 28);
            rig.run (400);
            press (rig, 28);
            expect (rig.state (0, 0) == ClipState::Playing);
            rig.run (50);
            const auto firstLayer = rig.copyClip (0, 0);

            press (rig, 28);   // overdub a whole second layer
            rig.run (500);
            press (rig, 28);
            expect (rig.state (0, 0) == ClipState::Playing);
            expectEquals (rig.slot (0, 0).layerCount.load(), 2);
            rig.run (50);
            expect (rig.copyClip (0, 0) != firstLayer);

            ccAt (rig, 28, 127);   // press starts a third layer at once...
            expect (rig.state (0, 0) == ClipState::Overdubbing);
            rig.run (650);         // ...and the hold takes it back and undoes layer two
            expect (rig.state (0, 0) == ClipState::Playing);
            expectEquals (rig.slot (0, 0).layerCount.load(), 1);
            expect (rig.copyClip (0, 0) == firstLayer);
            ccAt (rig, 28, 0);
            rig.run (100);
            expect (rig.copyClip (0, 0) == firstLayer);

            ccAt (rig, 28, 127);   // one layer left: the hold clears the track
            rig.run (650);
            ccAt (rig, 28, 0);
            expect (rig.state (0, 0) == ClipState::Empty);

            // a short press on a playing loop keeps its overdub
            press (rig, 28);
            rig.run (300);
            press (rig, 28);
            rig.run (100);
            ccAt (rig, 28, 127);
            ccAt (rig, 28, 0);
            rig.run (800);
            expect (rig.state (0, 0) == ClipState::Overdubbing);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("one hold never takes several layers at once: with none to undo the loop stays and the player is told");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            engine.setPressMode (PressMode::Overdub);
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            const auto hold = [&]
            {
                ccAt (rig, 28, 127);
                rig.run (650);
                ccAt (rig, 28, 0);
                rig.run (100);
            };
            const auto told = [&]
            {
                int count = 0;
                Engine::UiRequest request;
                while (engine.popUiRequest (request))
                    if (request.effect == Engine::kNoLayerToUndoEffect)
                    {
                        ++count;
                        expect (request.track == 0 && request.scene == 0);
                    }
                return count;
            };
            press (rig, 28);
            rig.run (400);
            press (rig, 28);
            std::vector<float> twoLayers;
            for (int layer = 0; layer < 2; ++layer)
            {
                rig.run (50);
                twoLayers = rig.copyClip (0, 0);
                press (rig, 28);
                rig.run (500);
                press (rig, 28);
            }
            rig.run (50);
            expectEquals (rig.slot (0, 0).layerCount.load(), 3);
            hold();
            expectEquals (rig.slot (0, 0).layerCount.load(), 2);
            expect (rig.copyClip (0, 0) == twoLayers);
            expectEquals (told(), 0);
            engine.setPressMode (PressMode::Mute);   // (its press records no layer the hold could take back)
            hold();
            expect (rig.state (0, 0) == ClipState::Playing, "two layers are left, none can be undone");
            expectEquals (rig.slot (0, 0).layerCount.load(), 2);
            expect (rig.copyClip (0, 0) == twoLayers);
            expectEquals (told(), 1);

            // so does a loop of a project that was opened
            const float* ptrs[] { twoLayers.data() };
            expect (engine.installClip (0, 0, ptrs, 1, (int64_t) twoLayers.size(), 0.0, 3));
            rig.run (100);
            hold();
            expect (rig.state (0, 0) != ClipState::Empty);
            expect (rig.copyClip (0, 0) == twoLayers);
            expectEquals (told(), 1);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("press mode MUTE (default): A records, closes, then mutes / unmutes; it never overdubs");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            engine.setPressMode (PressMode::Mute);
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            press (rig, 28);
            expect (rig.state (0, 0) == ClipState::Recording);
            rig.run (400);
            press (rig, 28);
            expect (rig.state (0, 0) == ClipState::Playing);
            expect (! engine.trackParams (0).mute.load());
            press (rig, 28);
            expect (rig.state (0, 0) == ClipState::Playing);   // not Overdubbing
            expect (engine.trackParams (0).mute.load());        // the mixer's M shows it
            rig.run (300);
            press (rig, 28);
            expect (rig.state (0, 0) == ClipState::Playing);
            expect (! engine.trackParams (0).mute.load());
            expectEquals (rig.slot (0, 0).layerCount.load(), 1);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("press mode MUTE: holding A still undoes the last layer (its press's mute is taken back), then clears");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            engine.setPressMode (PressMode::Mute);
            rig.sizes = { 64, 13, 101 };
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            press (rig, 28);
            rig.run (400);
            press (rig, 28);
            rig.run (50);
            const auto firstLayer = rig.copyClip (0, 0);
            rig.post (Command::Type::Overdub, 0, 0);   // a second layer from the clip menu
            rig.run (500);
            press (rig, 28);                           // a press finishes the menu's overdub
            expect (rig.state (0, 0) == ClipState::Playing);
            expectEquals (rig.slot (0, 0).layerCount.load(), 2);
            expect (! engine.trackParams (0).mute.load());
            rig.run (50);

            ccAt (rig, 28, 127);   // the press mutes at once...
            expect (engine.trackParams (0).mute.load());
            rig.run (650);         // ...the hold unmutes and undoes layer two
            expect (! engine.trackParams (0).mute.load());
            expect (rig.state (0, 0) == ClipState::Playing);
            expectEquals (rig.slot (0, 0).layerCount.load(), 1);
            rig.run (100);
            expect (rig.copyClip (0, 0) == firstLayer);
            ccAt (rig, 28, 0);

            ccAt (rig, 28, 127);   // one layer left: the hold clears the track
            rig.run (650);
            ccAt (rig, 28, 0);
            expect (rig.state (0, 0) == ClipState::Empty);
            expect (! engine.trackParams (0).mute.load());

            // a short press keeps its mute after the hold window
            press (rig, 28);
            rig.run (300);
            press (rig, 28);
            rig.run (100);
            ccAt (rig, 28, 127);
            ccAt (rig, 28, 0);
            rig.run (800);
            expect (engine.trackParams (0).mute.load());
            expect (rig.state (0, 0) == ClipState::Playing);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("the board's sound is the input chain's: a new, recording or selected track never changes it");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            ProjectInfo project;
            BoardController controller (engine, project, juce::File());
            juce::StringArray messages;
            controller.onStatus = [&messages] (const juce::String& m) { messages.add (m); };

            expect (controller.loadStartupSound());   // app open: the input chain plays "Clean"
            expect (project.inputFx == FxPresets::factory()[0].stack);
            expectEquals (controller.soundName(), juce::String ("Clean"));
            controller.update();

            recallPreset (rig, 2);   // preset 2 of bank 1 (Crunch)
            controller.update();
            const auto crunch = FxPresets::factory()[1].stack;
            expect (project.inputFx == crunch);
            expectEquals (controller.soundName(), juce::String ("Crunch"));
            expectEquals (controller.activeBankSlot(), 1);

            press (rig, 29);   // B: track 2 is selected and records the same chain
            expect (rig.state (1, 0) == ClipState::Recording);
            controller.update();
            expect (engine.recordsBoardInput (1));
            expect (project.inputFx == crunch && controller.liveStack() == crunch);
            expect (fxStackIsDry (project.trackFx[1]) && engine.getTrackChain (1) == nullptr, "a track has no sound of its own");
            expectEquals (controller.soundName(), juce::String ("Crunch"));
            expect (! messages.joinIntoString ("\n").contains ("keeps the sound of"));
            rig.block (1);

            // selecting a track that holds a loop: still the one sound
            std::vector<float> loop (300, 0.25f);
            const float* channels[] { loop.data() };
            expect (engine.installClip (2, 0, channels, 1, (int64_t) loop.size()));
            rig.run (10);
            rig.post (Command::Type::Select, 2, 0);
            rig.block (1);
            controller.update();
            expect (project.inputFx == crunch && controller.liveStack() == crunch);
            expectEquals (controller.soundName(), juce::String ("Crunch"));
            expectEquals (controller.activeBankSlot(), 1);
            for (int t = 0; t < kMaxTracks; ++t)
                expect (fxStackIsDry (project.trackFx[(size_t) t]));
        }

        beginTest ("app open: B on a one-track project adds track 2, which records the same input chain");
        {
            Rig rig (1000, 4, 0, 1);
            auto& engine = *rig.engine;
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            rig.block (1);
            expectEquals (engine.transport().numTracks.load(), 1);
            ProjectInfo project;
            BoardController controller (engine, project, juce::File());
            controller.loadStartupSound();
            controller.update();
            expect (engine.recordsBoardInput (0));
            expect (engine.trackParams (0).monitor.load());

            press (rig, 28);   // A: record, close, play
            rig.run (300);
            press (rig, 28);
            press (rig, 29);   // B
            expectEquals (engine.transport().numTracks.load(), 2);
            expect (rig.state (1, 0) == ClipState::Recording);
            expect (rig.state (0, 0) == ClipState::Playing);
            controller.update();
            expect (engine.recordsBoardInput (1));
            expect (project.inputFx == FxPresets::factory()[0].stack);
            expectEquals (controller.soundName(), juce::String ("Clean"));
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("a preset recall changes the input chain whatever track is selected, without interrupting playback");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            ProjectInfo project;
            BoardController controller (engine, project, juce::File());
            controller.loadStartupSound();
            press (rig, 28);
            rig.run (300);
            press (rig, 28);
            expect (rig.state (0, 0) == ClipState::Playing);
            controller.update();
            rig.run (600);   // the close has written its seam
            const auto recorded = rig.copyClip (0, 0);

            rig.post (Command::Type::Select, 3, 0);   // track 4 selected, nothing recording
            rig.block (1);
            controller.update();
            expect (project.inputFx == FxPresets::factory()[0].stack);
            recallPreset (rig, 3);                      // preset 3 (Lead)
            const auto playedBefore = rig.slot (0, 0).gen.load();
            controller.update();
            expectEquals (controller.bank(), 0);
            expect (project.inputFx == FxPresets::factory()[2].stack);
            for (int t = 0; t < kMaxTracks; ++t)
                expect (fxStackIsDry (project.trackFx[(size_t) t]) && engine.getTrackChain (t) == nullptr);
            rig.run (200);
            expect (rig.state (0, 0) == ClipState::Playing);
            expectEquals ((int) rig.slot (0, 0).gen.load(), (int) playedBefore);   // the loop itself never changed
            expect (rig.copyClip (0, 0) == recorded, "a recorded loop keeps the sound it was recorded with");

            recallPreset (rig, 1);   // preset 1: Clean
            controller.update();
            expectEquals (controller.bank(), 0);
            expect (project.inputFx == FxPresets::factory()[0].stack);
            expectEquals (controller.activeBankSlot(), 0);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("FUNCTION 2: tap switches between LOOPER and PEDALBOARD; LOOPER hold flips the scene switch; TAP stops / plays all");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            press (rig, 28);
            rig.run (300);
            press (rig, 28);
            press (rig, 29);
            rig.run (300);
            press (rig, 29);
            rig.run (400);   // the second loop may close on a multiple of the first
            expect (rig.state (0, 0) == ClipState::Playing && rig.state (1, 0) == ClipState::Playing);
            expect (engine.fbv().mode() == BoardMode::Loop);

            const auto hold = [&rig] (int cc)
            {
                ccAt (rig, cc, 127);
                rig.run (650);
                ccAt (rig, cc, 0);
                rig.run (10);
            };
            for (auto mode : { BoardMode::Loop, BoardMode::Pedalboard })
            {
                expect (engine.fbv().mode() == mode);
                if (mode == BoardMode::Loop)   // (PEDALBOARD: the hold records, FbvTwoModes)
                {
                    expect (engine.sceneSwitch() == SceneSwitch::LoopEnd);
                    hold (21);   // HOLD FUNCTION 2: the scene switch flips, the mode stays, the loops play on
                    expect (engine.sceneSwitch() == SceneSwitch::Immediate);
                    expect (engine.fbv().mode() == mode);
                    expect (rig.state (0, 0) == ClipState::Playing && rig.state (1, 0) == ClipState::Playing);
                    hold (21);   // and back
                    expect (engine.sceneSwitch() == SceneSwitch::LoopEnd);
                    expect (engine.fbv().mode() == mode);

                    ccAt (rig, 32, 127);   // TAP: stop all, on the release (its hold is the tuner)
                    expect (rig.state (0, 0) == ClipState::Playing && rig.state (1, 0) == ClipState::Playing);
                    ccAt (rig, 32, 0);
                    rig.run (10);
                    expect (rig.state (0, 0) == ClipState::Stopped && rig.state (1, 0) == ClipState::Stopped);
                    expect (! engine.transport().running.load());
                    press (rig, 32);   // and play all
                    rig.run (10);
                    expect (rig.state (0, 0) == ClipState::Playing && rig.state (1, 0) == ClipState::Playing);
                    hold (32);   // HOLD TAP: the tuner, nothing stops
                    expect (engine.fbv().tunerActive());
                    expect (rig.state (0, 0) == ClipState::Playing && rig.state (1, 0) == ClipState::Playing);
                    press (rig, 32);   // TAP closes the tuner without stopping
                    rig.run (10);
                    expect (! engine.fbv().tunerActive());
                    expect (rig.state (0, 0) == ClipState::Playing && rig.state (1, 0) == ClipState::Playing);
                    expect (engine.sceneSwitch() == SceneSwitch::LoopEnd);
                    expect (engine.fbv().mode() == mode);
                }

                ccAt (rig, 21, 127);   // Only LOOPER has a hold action.
                expect (engine.fbv().mode() == BoardMode::Loop);
                ccAt (rig, 21, 0);
                expect (engine.fbv().mode() != mode);
                rig.run (10);
                expect (rig.state (0, 0) == ClipState::Playing && rig.state (1, 0) == ClipState::Playing);   // audio untouched
            }
            expect (engine.fbv().mode() == BoardMode::Loop);
            expect (! engine.boardSwitches().scenes);
            expectEquals ((int) engine.fbv().overlayRequests(), 0);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("FUNCTION 1: tap adds a selected, monitored empty track and never changes the sound, records nothing; holding adds once");
        {
            Rig rig (1000, 4, 0, 1);
            auto& engine = *rig.engine;
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            rig.block (1);
            ProjectInfo project;
            BoardController controller (engine, project, juce::File());
            juce::StringArray messages;
            controller.onStatus = [&messages] (const juce::String& m) { messages.add (m); };
            controller.loadStartupSound();
            controller.update();
            recallPreset (rig, 2);   // Crunch on track 1
            controller.update();
            press (rig, 28);   // A: a loop on track 1
            rig.run (300);
            press (rig, 28);
            expect (rig.state (0, 0) == ClipState::Playing);
            const auto layersBefore = rig.slot (0, 0).layerCount.load();

            ccAt (rig, 20, 127);
            expectEquals (engine.transport().numTracks.load(), 2);   // immediate, no hold
            ccAt (rig, 20, 0);
            rig.block (1);
            expectEquals (engine.transport().numTracks.load(), 2);
            expectEquals (engine.transport().selectedTrack.load(), 1);   // the new track is live
            expect (rig.state (1, 0) == ClipState::Empty);               // nothing records
            expect (rig.state (0, 0) == ClipState::Playing);             // the transport is untouched
            expectEquals (rig.slot (0, 0).layerCount.load(), layersBefore);
            controller.update();
            expect (project.inputFx == FxPresets::factory()[1].stack);   // the input chain: untouched
            expect (controller.liveStack() == FxPresets::factory()[1].stack);
            expect (fxStackIsDry (project.trackFx[1]) && engine.getTrackChain (1) == nullptr);
            expect (engine.recordsBoardInput (1));
            expectEquals (controller.soundName(), juce::String ("Crunch"));
            expect (engine.trackParams (1).monitor.load());
            expect (messages.joinIntoString ("\n").contains ("added (nothing recording)"));

            // Holding FUNCTION 1 adds exactly one track and preserves the last layer.
            press (rig, 28);   // A: track 1 live again, overdub a whole layer, keep it
            rig.run (500);
            press (rig, 28);
            expectEquals (rig.slot (0, 0).layerCount.load(), 2);
            ccAt (rig, 20, 127);
            rig.run (650);
            ccAt (rig, 20, 0);
            rig.run (10);
            expectEquals (rig.slot (0, 0).layerCount.load(), 2);
            expectEquals (engine.transport().numTracks.load(), 3);
            expectEquals (rig.callbackAllocations, 0LL);

            // 16 tracks: the tap adds nothing and says why
            Rig full (1000, 4, 0, kMaxTracks);
            ProjectInfo fullProject;
            BoardController fullController (*full.engine, fullProject, juce::File());
            juce::StringArray fullMessages;
            fullController.onStatus = [&fullMessages] (const juce::String& m) { fullMessages.add (m); };
            fullController.update();
            press (full, 20);
            full.block (1);
            fullController.update();
            expectEquals (full.engine->transport().numTracks.load(), kMaxTracks);
            expect (fullMessages.joinIntoString ("\n").contains ("All 16 tracks are in use"));
            expectEquals (full.callbackAllocations, 0LL);
        }

        beginTest ("LOOPER: direct scenes switch at loop end, and A records into an empty scene immediately");
        {
            Rig rig (1000, 4, 0, 2);
            auto& engine = *rig.engine;
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            press (rig, 28);   // scene 1, track 1: a 400-sample loop
            rig.run (400);
            press (rig, 28);
            expect (rig.state (0, 0) == ClipState::Playing);
            std::vector<float> loop (400, 0.25f);
            const float* channels[] { loop.data() };
            expect (engine.installClip (1, 1, channels, 1, (int64_t) loop.size()));   // scene 2, track 2
            rig.run (10);
            expect (rig.state (1, 1) == ClipState::Stopped);

            expect (! engine.boardSwitches().scenes);
            rig.run (100);
            const auto lengthOne = engine.transport().sceneLength[0].load();
            expect (lengthOne >= 400 && lengthOne < 420);
            press (rig, 25);   // MODULATION: scene 2 (on the release: its hold is preset 2), queued for scene 1's loop end
            expectEquals (engine.transport().selectedScene.load(), 1);
            expect (rig.state (1, 1) == ClipState::Stopped && rig.slot (1, 1).getPending() == Pending::Play);
            int64_t waited = 0;
            while (rig.state (1, 1) != ClipState::Playing && waited < 1000)
            {
                rig.block (1);
                ++waited;
            }
            expect (rig.state (1, 1) == ClipState::Playing);
            expect (waited > 1 && waited <= lengthOne);
            rig.run (700);
            expect (rig.state (1, 1) == ClipState::Playing);
            expect (rig.state (0, 0) == ClipState::Stopped);

            press (rig, 26);   // DELAY selects empty scene 3
            expectEquals (engine.transport().selectedScene.load(), 2);
            expect (rig.state (1, 1) == ClipState::Playing);
            expect (rig.state (0, 2) == ClipState::Empty && rig.state (1, 2) == ClipState::Empty);
            press (rig, 28);   // A still addresses track 1
            expect (rig.state (0, 2) == ClipState::Recording);
            expect (rig.state (1, 1) == ClipState::Stopped);
            expectEquals (engine.transport().activeScene.load(), 2);
            expectEquals ((int) engine.transport().masterLength.load(), 0);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("LOOPER: tap BANK pages A-D by four on the release and clamps; A then acts on track 5; a BANK hold never pages");
        {
            Rig rig (1000, 4, 0, 4);
            auto& engine = *rig.engine;
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            const auto hold = [&rig] (int cc)
            {
                ccAt (rig, cc, 127);
                rig.run (650);
                ccAt (rig, cc, 0);
            };
            const auto page = [&engine]
            {
                const auto& ts = engine.transport();
                return Engine::switchPage (engine.boardSwitches(), ts.numTracks.load(), ts.numScenes.load());
            };
            ccAt (rig, 22, 127);
            expectEquals (page(), 0);   // BANK UP has a hold (the scene switch): the tap waits for the release
            ccAt (rig, 22, 0);
            expectEquals (page(), 1);   // tracks 5-8 (4 tracks: 5-8 are the empty switches that add one)
            expectEquals (engine.transport().boardBank.load(), 0);   // no FX bank moves

            press (rig, 28);   // A = track 5: added, live, recording
            expectEquals (engine.transport().numTracks.load(), 5);
            expectEquals (engine.transport().selectedTrack.load(), 4);
            expect (rig.state (4, 0) == ClipState::Recording);
            expect (rig.state (0, 0) == ClipState::Empty);
            rig.run (300);
            press (rig, 28);
            expect (rig.state (4, 0) == ClipState::Playing);
            hold (28);         // HOLD A: its one layer cleared, on track 5
            expect (rig.state (4, 0) == ClipState::Empty);

            press (rig, 22);   // 5 tracks: 9-12 is not reachable yet, the page stays
            expectEquals (page(), 1);
            press (rig, 23);
            press (rig, 23);   // clamps at 1-4
            expectEquals (page(), 0);
            expectEquals (engine.transport().boardBank.load(), 0);

            // HOLD BANK UP: the scene switch flips (at loop end <-> immediately), no paging, A-D stay on tracks
            expect (engine.sceneSwitch() == SceneSwitch::LoopEnd);
            ccAt (rig, 22, 127);
            rig.run (650);
            expect (engine.sceneSwitch() == SceneSwitch::Immediate);   // at 600 ms, while held
            ccAt (rig, 22, 0);
            expectEquals (page(), 0);   // the hold fired: the tap does not page
            expect (! engine.boardSwitches().scenes);
            hold (22);
            expect (engine.sceneSwitch() == SceneSwitch::LoopEnd);
            expectEquals (page(), 0);
            press (rig, 22);
            expectEquals (page(), 1);
            press (rig, 27);   // REVERB stays scene 4 on any track page
            expectEquals (engine.transport().selectedScene.load(), 3);
            expectEquals (page(), 1);

            // HOLD BANK DOWN: redo (nothing to redo here), without paging; the press mode stays
            const auto pressMode = engine.pressMode();
            hold (23);
            expectEquals (page(), 1);   // the hold fired: the tap does not page
            expect (engine.pressMode() == pressMode);
            expect (engine.sceneSwitch() == SceneSwitch::LoopEnd);
            expect (! engine.boardSwitches().scenes);
            press (rig, 23);            // a tap still pages down
            expectEquals (page(), 0);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("LOOPER: HOLD BANK DOWN redoes the layer a hold undid (A), on the selected track; a second hold has nothing left");
        {
            Rig rig (1000, 4, 0, 2);
            auto& engine = *rig.engine;
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            const auto hold = [&rig] (int cc)
            {
                ccAt (rig, cc, 127);
                rig.run (650);
                ccAt (rig, cc, 0);
                rig.run (10);
            };
            const auto page = [&engine]
            {
                const auto& ts = engine.transport();
                return Engine::switchPage (engine.boardSwitches(), ts.numTracks.load(), ts.numScenes.load());
            };
            engine.setPressMode (PressMode::Overdub);
            for (const auto track : { 0, 1 })
            {
                const auto cc = 28 + track;   // A / B
                press (rig, cc);              // record a 400-sample loop
                rig.run (400);
                press (rig, cc);
                expect (rig.state (track, 0) == ClipState::Playing);
                press (rig, cc);              // overdub one whole layer and keep it
                rig.run (500);
                press (rig, cc);
                rig.run (10);
                expectEquals (rig.slot (track, 0).layerCount.load(), 2);
            }
            const auto layered = rig.copyClip (0, 0);

            // A is live (B played last): HOLD A undoes track 1's layer (and makes it live); HOLD BANK DOWN brings it back
            hold (28);
            expectEquals (rig.slot (0, 0).layerCount.load(), 1);
            expectEquals (engine.transport().selectedTrack.load(), 0);
            const auto undone = rig.copyClip (0, 0);
            expect (undone != layered);
            hold (23);
            expectEquals (rig.slot (0, 0).layerCount.load(), 2);
            expect (rig.copyClip (0, 0) == layered, "the redone loop is the layered one, sample for sample");
            expectEquals (rig.slot (1, 0).layerCount.load(), 2);   // track 2 untouched
            expectEquals (page(), 0);                              // no paging
            hold (23);   // nothing left to redo: unchanged
            expectEquals (rig.slot (0, 0).layerCount.load(), 2);
            expect (rig.copyClip (0, 0) == layered);

            // Repeat HOLD A, then HOLD BANK DOWN
            hold (28);
            expectEquals (rig.slot (0, 0).layerCount.load(), 1);
            expect (rig.copyClip (0, 0) == undone);
            expectEquals (engine.transport().numTracks.load(), 2);   // FUNCTION 1's tap (add a track) did not fire
            hold (23);
            expectEquals (rig.slot (0, 0).layerCount.load(), 2);
            expect (rig.copyClip (0, 0) == layered);
            expectEquals (page(), 0);
            expect (rig.state (0, 0) == ClipState::Playing && rig.state (1, 0) == ClipState::Playing);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("the press mode and the mute timing persist in the app settings; MUTE / Instant by default");
        {
            AppSettings fresh;
            expect (fresh.pressMode == PressMode::Mute);
            expect (fresh.muteTiming == MuteTiming::Instant);
            for (const auto mode : { PressMode::Overdub, PressMode::Mute })
                for (const auto timing : { MuteTiming::NextBar, MuteTiming::NextBeat, MuteTiming::Instant })
                {
                    AppSettings settings;
                    settings.pressMode = mode;
                    settings.muteTiming = timing;
                    const auto file = juce::File::createTempFile (".json");
                    expect (settings.save (file));
                    AppSettings restored;
                    expect (restored.load (file));
                    file.deleteFile();
                    expect (restored.pressMode == mode);
                    expect (restored.muteTiming == timing);
                }
        }

        beginTest ("A-D pages persist in the app settings; the mode starts on TRACKS");
        {
            Engine::BoardSwitches switches;
            switches.scenes = true;
            switches.trackPage = 2;
            switches.scenePage = 1;
            AppSettings settings;
            settings.boardSwitchScenes = switches.scenes;
            settings.boardTrackPage = switches.trackPage;
            settings.boardScenePage = switches.scenePage;
            const auto file = juce::File::createTempFile (".json");
            expect (settings.save (file));
            AppSettings restored;
            expect (restored.load (file));
            file.deleteFile();
            expect (! restored.boardSwitchScenes);
            expectEquals (restored.boardTrackPage, 2);
            expectEquals (restored.boardScenePage, 1);

            Rig rig (1000, 4, 0, 9);
            rig.engine->setBoardSwitches ({ restored.boardSwitchScenes, restored.boardTrackPage, restored.boardScenePage });
            expect (rig.engine->boardSwitches() == Engine::BoardSwitches { false, 2, 1 });
            expectEquals (Engine::switchPage (switches, 9, 8), 1);                                // scenes 5-8
            expectEquals (Engine::switchPage ({ false, 2, 1 }, 9, 8), 2);                         // tracks 9-12
            expectEquals (Engine::switchPage ({ false, 3, 0 }, 2, 8), 0);                         // clamped to what exists
        }

        beginTest ("pedal VOL (CC35, power-up default): input volume before recording, heel silent, toe unity");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            ProjectInfo project;
            BoardController controller (engine, project, juce::File());
            ProjectIO::installTrackChains (engine, project);   // the input chain, every slot off (no wah): what is recorded is the pedal's work alone
            rig.block (1);
            // through the device MIDI queue, as the FBV sends it
            const auto push = [&] (int cc, int value)
            {
                const uint8_t d[3] { 0xb0, (uint8_t) cc, (uint8_t) value };
                engine.pushMidi (d, 3);
                rig.block (1);
            };
            expect (! engine.fbv().pedalWah());   // power-up: VOL
            expectWithinAbsoluteError (engine.getInputPedalGain(), 1.0f, 1.0e-6f);

            // The root cause of "the volume pedal doesn't work": it used to set the loop playback
            // gain, which the live guitar and the recording never pass through.
            const auto record = [&] (int track, int scene)
            {
                rig.cycle (track, scene);
                rig.run (200);
                rig.cycle (track, scene);
                rig.run (10);
                expect (rig.state (track, scene) == ClipState::Playing);
            };
            push (35, 0);   // heel
            rig.run (300);  // the ~10 ms smoothing settles
            expectWithinAbsoluteError (engine.getInputPedalGain(), 0.0f, 1.0e-6f);
            record (0, 0);
            float peak = 0.0f;
            for (int64_t i = 0; i < rig.length (0, 0); ++i)
                peak = std::max (peak, std::abs (rig.sample (0, 0, i)));
            expectEquals (peak, 0.0f);   // heel: silent input, silent recording

            push (35, 127);  // toe: unity
            rig.run (300);
            record (1, 1);
            const auto anchor = rig.anchor (1, 1), len = rig.length (1, 1);
            expectEquals (rig.sample (1, 1, len - 1), rig.rampAt (anchor + len - 1));

            push (35, 64);   // audio taper: half travel is (64/127)^2
            rig.run (300);
            const auto taper = (64.0f / 127.0f) * (64.0f / 127.0f);
            expectWithinAbsoluteError (engine.getInputPedalGain(), taper, 1.0e-6f);
            record (2, 2);
            const auto a2 = rig.anchor (2, 2), l2 = rig.length (2, 2);
            expectWithinAbsoluteError (rig.sample (2, 2, l2 - 1) / rig.rampAt (a2 + l2 - 1), taper, 1.0e-4f);
            expectWithinAbsoluteError (engine.trackParams (0).volume.load(), 1.0f, 1.0e-6f);   // loop gain untouched

            push (36, 0);    // PEDAL 2 stays the live track's output (loop) volume
            expectWithinAbsoluteError (engine.trackParams (0).volume.load(), 0.0f, 0.001f);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("pedal WAH (CC34) switches the chain's wah on; CC35 bypasses it; CC33 never double-toggles");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            ProjectInfo project;
            BoardController controller (engine, project, juce::File());
            controller.loadStartupSound();   // Clean: no wah
            rig.block (1);
            const auto push = [&] (int cc, int value)
            {
                const uint8_t d[3] { 0xb0, (uint8_t) cc, (uint8_t) value };
                engine.pushMidi (d, 3);
                rig.block (1);
            };
            const auto wahPosition = [&]
            {
                for (const auto& slot : ProjectIO::liveInputFx (engine, project))
                    if (slot.type == FxType::Wah)
                        return slot.bypassed ? -1.0f : slot.values[0];
                return -2.0f;   // no wah
            };
            push (35, 90);
            const auto volume = engine.getInputPedalGain();

            // FBV order: toe switch (CC33) first, then the pedal sends on its other CC
            push (33, 127);
            push (33, 0);
            push (34, 20);
            controller.update();
            rig.block (1);
            expect (engine.fbv().pedalWah());
            // the chain's own wah (slot 2) is switched on, on the audio thread; nothing is inserted
            expect (isTrackChain (project.inputFx));
            expectWithinAbsoluteError (wahPosition(), 20.0f / 127.0f, 1.0e-4f);
            expect (controller.liveHasWah());
            push (34, 100);
            expectWithinAbsoluteError (wahPosition(), 100.0f / 127.0f, 1.0e-4f);
            expectWithinAbsoluteError (engine.getInputPedalGain(), volume, 1.0e-6f);   // VOL stays where it was

            // back: toe switch hint, then CC35 arrives -> VOL, wah bypassed; one mode change only
            push (33, 127);
            push (33, 0);
            push (35, 127);
            controller.update();
            expect (! engine.fbv().pedalWah());
            expectEquals (wahPosition(), -1.0f);
            expectWithinAbsoluteError (engine.getInputPedalGain(), 1.0f, 1.0e-6f);

            // a toe switch press with no pedal CC after it still flips the mode
            rig.run (500);
            push (33, 127);
            push (33, 0);
            rig.block (1);
            controller.update();
            expect (engine.fbv().pedalWah());
            expect (wahPosition() >= 0.0f);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("learned pedal overrides from before the pedal fix are dropped, later ones kept");
        {
            MidiMapping old;
            old.bind (Target::continuous (Continuous::SelectedTrackVolume), { MidiBinding::Type::CC, 1, 35, TriggerMode::Press });
            auto saved = old.toVar();
            const uint8_t cc35[] { 0xb0, 35, 64 };
            MidiMatch hits[4];

            MidiMapping kept;
            kept.fromVar (saved);   // learned after the fix: the user's explicit choice stays
            expectEquals (kept.match (cc35, 3, hits, 4, BoardMode::Loop), 1);
            expect (hits[0].target == Target::continuous (Continuous::SelectedTrackVolume));

            saved.getDynamicObject()->setProperty ("profile", "loopmind-1");
            MidiMapping migrated;
            migrated.fromVar (saved);
            expectEquals (migrated.match (cc35, 3, hits, 4, BoardMode::Loop), 1);
            expect (hits[0].target == Target::continuous (Continuous::LivePedal));
        }
    }
};

FbvOneModeTest fbvOneModeTest;
class BoardKeysTest : public juce::UnitTest
{
public:
    BoardKeysTest() : juce::UnitTest ("BoardKeys", "MIDI") {}

    void runTest() override
    {
        beginTest ("every switch has one key, laid out like the board");
        {
            std::set<char> keys;
            for (int i = 0; i < kNumBoardSlots; ++i)
            {
                const auto slot = (BoardSlot) i;
                const auto key = BoardKeys::keyFor (slot);
                const bool pedal = slot == BoardSlot::ExpressionPedal || slot == BoardSlot::ExpressionPedal2;
                if (slot == BoardSlot::ExpressionJack)
                    expectEquals ((int) key, 0);
                else
                    expect (key != 0, boardSlotInfo (slot).id);
                if (key != 0 && ! pedal)
                {
                    expect (keys.insert (key).second, "duplicate key");
                    expect (BoardKeys::slotForKey ((uint32_t) (uint8_t) key) == slot);
                }
            }
            expect (BoardKeys::slotForKey ('n') == BoardSlot::A);
            expect (BoardKeys::slotForKey ('/') == BoardSlot::Tap);
            expect (BoardKeys::slotForKey ('y') == BoardSlot::BankUp);
            expect (BoardKeys::slotForKey ('h') == BoardSlot::BankDown);
            expect (BoardKeys::slotForKey (';') == BoardSlot::Reverb);
            for (auto taken : { 'B', 'X', 'S', 'T', 'E', 'P', 'C' })   // the app's other letter shortcuts
                expect (BoardKeys::slotForKey ((uint32_t) taken) == BoardSlot::None, juce::String::charToString (taken));
        }

        beginTest ("a key sends the slot's own binding: the profile CC, else the learned one");
        {
            MidiMapping mapping;
            uint8_t out[3] {};
            expectEquals (BoardKeys::message (BoardKeys::bindingFor (mapping, BoardSlot::A), 127, out), 3);
            expect (out[0] == 0xb0 && out[1] == 28 && out[2] == 127);
            BoardKeys::message (BoardKeys::bindingFor (mapping, BoardSlot::A), 0, out);
            expectEquals ((int) out[2], 0);
            expectEquals (BoardKeys::message (BoardKeys::bindingFor (mapping, BoardKeys::pedalSlot (false)), 80, out), 3);
            expect (out[1] == 35 && out[2] == 80);

            mapping.bind (defaultBoardTarget (BoardSlot::A, BoardMode::Loop), { MidiBinding::Type::CC, 2, 60, TriggerMode::Press }, BoardSlot::A);
            BoardKeys::message (BoardKeys::bindingFor (mapping, BoardSlot::A), 127, out);
            expect (out[0] == 0xb1 && out[1] == 60 && out[2] == 127);
            expectEquals (BoardKeys::message ({ MidiBinding::Type::Program, 1, 5, TriggerMode::Press }, 0, out), 0);
        }

        beginTest ("the A key records on track 1 like the board's A switch");
        {
            Rig r (48000, 0.1);
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.run (4096);
            uint8_t out[3] {};
            const auto size = BoardKeys::message (BoardKeys::bindingFor (r.engine->mapping(), BoardKeys::slotForKey ('N')), 127, out);
            r.engine->pushMidi (out, size);
            r.block (64);
            BoardKeys::message (BoardKeys::bindingFor (r.engine->mapping(), BoardSlot::A), 0, out);
            r.engine->pushMidi (out, size);
            r.block (64);
            expect (r.state (0, 0) == ClipState::Recording);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("the app routes keys to the board before its letter shortcuts");
        {
            const auto text = juce::File (LOOPMIND_SOURCE_DIR).getChildFile ("src/ui/MainComponent.cpp").loadFileAsString();
            const auto board = text.indexOf ("if (boardKeyPressed (key)) return true;");
            expect (board > 0);
            expect (board < text.indexOf ("if (ch == 'B') { toggleBoard(); return true; }"));
            expect (text.contains ("releaseBoardKeys (true)"));
        }
    }
};

/** The two-mode board: LOOPER (A-D tracks / scenes, four quick effects) and PEDALBOARD (every
    switch a stompbox on the live track), switched by a tap on FUNCTION 2. */
class FbvTwoModesTest : public juce::UnitTest
{
public:
    FbvTwoModesTest() : juce::UnitTest ("FbvTwoModes", "MIDI") {}

    /** A PEDALBOARD rig: track chains installed, Clean on track 1, the board in PEDALBOARD. */
    struct Board
    {
        Rig rig { 1000, 4 };
        Engine& engine = *rig.engine;
        ProjectInfo project;
        BoardController controller { engine, project, juce::File() };

        Board()
        {
            ProjectIO::installTrackChains (engine, project);
            controller.loadStartupSound();
            rig.block (1);
            controller.update();
            engine.setBoardMode (BoardMode::Pedalboard);
        }

        FxStackConfig chain() const { return toTrackChain (ProjectIO::liveInputFx (engine, project)).chain; }
        bool on (int code) const { return ! chain()[(size_t) code].bypassed; }
        float value (int code, int parameter) const { return chain()[(size_t) code].values[(size_t) parameter]; }
        PedalAim aim() const { return engine.fbv().pedalAim(); }
        void pedal (int cc, int value) { ccAt (rig, cc, value); controller.update(); }
        void tap (int cc) { press (rig, cc); controller.update(); }
    };

    void runTest() override
    {
        const auto hold = [] (Rig& rig, int cc)
        {
            ccAt (rig, cc, 127);
            rig.run (650);
            ccAt (rig, cc, 0);
        };

        beginTest ("PEDALBOARD (Logic layout): each switch's default; stompboxes switch on the live track, STOMP-REVERB and TAP on release, A-D on the press");
        {
            Board board;
            auto& engine = board.engine;
            auto& rig = board.rig;
            auto& controller = board.controller;
            const std::pair<BoardSlot, int> defaults[] {
                { BoardSlot::BankUp, BoardStomps::pedalCode (PedalAim::DelayTime) },
                { BoardSlot::Function1, BoardStomps::pedalCode (PedalAim::Whammy) },
                { BoardSlot::BankDown, TrackSlot::AutoFunk },
                { BoardSlot::Stomp, TrackSlot::Tremolo }, { BoardSlot::Modulation, TrackSlot::Chorus },
                { BoardSlot::Delay, TrackSlot::Delay }, { BoardSlot::Reverb, TrackSlot::Reverb },
                { BoardSlot::A, BoardStomps::kNone }, { BoardSlot::B, TrackSlot::Phaser }, { BoardSlot::C, TrackSlot::Compressor },
                { BoardSlot::D, TrackSlot::Drive2 }, { BoardSlot::Tap, TrackSlot::Drive1 },
            };
            for (const auto& [slot, code] : defaults)
            {
                expectEquals (engine.stompAssignment (BoardMode::Pedalboard, slot), code, slotLabelText (slot));
                if (slot == BoardSlot::A) continue;   // A is a loop command, tested below
                if (BoardStomps::isPedal (code))
                    continue;   // the pedal targets: their own tests below
                const auto cc = (int) FbvLoopMindProfile::ccFor (slot);
                const auto before = controller.stompState (code);
                expect (before == 0 || before == 1);
                // STOMP-REVERB (H: preset 1-4) and TAP (H: tuner) wait for the release; A-D switch on the press
                const bool waits = slot == BoardSlot::BankDown || slot == BoardSlot::Tap || (slot >= BoardSlot::Stomp && slot <= BoardSlot::Reverb);
                ccAt (rig, cc, 127);
                controller.update();
                expectEquals (controller.stompState (code), waits ? before : 1 - before, BoardStomps::name (code));
                ccAt (rig, cc, 0);
                controller.update();
                expectEquals (controller.stompState (code), 1 - before, BoardStomps::name (code));
                press (rig, cc);   // and back
                controller.update();
                expectEquals (controller.stompState (code), before, BoardStomps::name (code));
            }
            expectEquals (BoardStomps::sticker (TrackSlot::AutoFunk), juce::String ("AUTO FUNK"));
            expectEquals (BoardStomps::sticker (TrackSlot::Tremolo), juce::String ("TREM"));
            expectEquals (BoardStomps::sticker (TrackSlot::Compressor), juce::String ("COMP"));
            expectEquals (BoardStomps::sticker (BoardStomps::pedalCode (PedalAim::DelayTime)), juce::String ("DLY TIME"));
            expect (isTrackChain (board.project.inputFx), "switched in the chain, nothing inserted");
            expectEquals (engine.transport().selectedTrack.load(), 0);
            expect (rig.state (0, 0) == ClipState::Empty && rig.state (1, 0) == ClipState::Empty);
            expectEquals (engine.transport().boardBank.load(), 0);

            // HOLD TAP: the tuner, Drive 1 untouched
            const auto drive = controller.stompState (TrackSlot::Drive1);
            hold (rig, 32);
            controller.update();
            expect (engine.fbv().tunerActive());
            expectEquals (controller.stompState (TrackSlot::Drive1), drive);
            press (rig, 32);   // TAP closes the tuner
            expect (! engine.fbv().tunerActive());

            // a switch assigned the wah latches it (no toe switch); one assigned nothing does nothing
            engine.setStompAssignment (BoardMode::Pedalboard, BoardSlot::B, TrackSlot::Wah);
            press (rig, 29);
            controller.update();
            expect (engine.transport().wahLatched.load());
            expectEquals (controller.stompState (TrackSlot::Wah), 1);
            press (rig, 29);
            controller.update();
            expect (! engine.transport().wahLatched.load());
            engine.setStompAssignment (BoardMode::Pedalboard, BoardSlot::B, BoardStomps::kNone);
            const auto stack = board.project.inputFx;
            press (rig, 29);
            controller.update();
            expect (board.project.inputFx == stack);

            // Plugin 1 with no plugin on the live track: nothing flips, the status says why
            juce::StringArray messages;
            controller.onStatus = [&messages] (const juce::String& m) { messages.add (m); };
            engine.setStompAssignment (BoardMode::Pedalboard, BoardSlot::B, BoardStomps::kPluginBase);
            press (rig, 29);
            controller.update();
            expect (messages.joinIntoString ("\n").contains ("No plugin in insert 1"), messages.joinIntoString ("\n"));
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("PEDALBOARD: a click on B is one press for a learned toggle CC and a momentary CC; STOMP still waits for the release");
        {
            for (const auto trigger : { TriggerMode::AnyChange, TriggerMode::Press })
            {
                const bool toggle = trigger == TriggerMode::AnyChange;
                Board board;
                auto& engine = board.engine;
                auto& controller = board.controller;
                bindBoard (engine, BoardSlot::B, 20, trigger);   // as learned from the board's own B switch
                bindBoard (engine, BoardSlot::Stomp, 21, trigger);
                BoardKeys::Switches switches;   // what MainComponent::sendBoardSwitch sends for a click
                const auto edge = [&] (BoardSlot slot, bool down)
                {
                    uint8_t out[3] {};
                    if (const auto size = switches.message (slot, BoardKeys::bindingFor (engine.mapping(), slot), down, out); size > 0)
                        engine.pushMidi (out, size);
                    board.rig.block (1);
                    controller.update();
                };
                const auto kind = toggle ? juce::String ("toggle") : juce::String ("momentary");

                const auto phaser = controller.stompState (TrackSlot::Phaser);
                expect (phaser == 0 || phaser == 1);
                const auto hits = engine.transport().midiHits.load();
                edge (BoardSlot::B, true);
                expectEquals (controller.stompState (TrackSlot::Phaser), 1 - phaser, kind + ": B switches on the press");
                edge (BoardSlot::B, false);
                expectEquals (controller.stompState (TrackSlot::Phaser), 1 - phaser, kind + ": the release is no second press");
                expectEquals ((int) (engine.transport().midiHits.load() - hits), 1, kind + ": one press registered");
                edge (BoardSlot::B, true);   // a second click switches it back
                edge (BoardSlot::B, false);
                expectEquals (controller.stompState (TrackSlot::Phaser), phaser, kind);

                // STOMP: a momentary switch waits for the release (its hold recalls preset 1); a toggle has no hold
                const auto trem = controller.stompState (TrackSlot::Tremolo);
                edge (BoardSlot::Stomp, true);
                expectEquals (controller.stompState (TrackSlot::Tremolo), toggle ? 1 - trem : trem, kind);
                edge (BoardSlot::Stomp, false);
                expectEquals (controller.stompState (TrackSlot::Tremolo), 1 - trem, kind);
                expectEquals (board.rig.callbackAllocations, 0LL);
            }

            const auto text = juce::File (LOOPMIND_SOURCE_DIR).getChildFile ("src/ui/MainComponent.cpp").loadFileAsString();
            expect (text.contains ("pedalboard.onBoardSlot = [this] (BoardSlot slot, bool down) { sendBoardSwitch (slot, down); };"));
            expect (text.contains ("sendBoardSwitch (slot, true);") && text.contains ("sendBoardSwitch (it->slot, false);"));
        }

        beginTest ("Migrate learned loopmind-11 switches to A record and Bank Up delay without changing CCs");
        {
            MidiMapping mapping;
            mapping.fromVar (juce::JSON::parse (R"({"profile":"loopmind-11","entries":[
                {"board":"a","target":"cycleTrack1","fxTarget":"stompSwitch","fxHold":"","valid":true,"type":1,"channel":1,"number":61},
                {"board":"bankUp","target":"pageSwitchesUp","fxTarget":"cycle","fxHold":"","valid":true,"type":1,"channel":1,"number":60}]})"));
            const auto a = mapping.getEntry (mapping.findBoardEntry (BoardSlot::A));
            const auto up = mapping.getEntry (mapping.findBoardEntry (BoardSlot::BankUp));
            expect (a.fxTarget == Target::action (Action::Cycle) && a.fxHold == Action::UndoLive && a.binding.number == 61);
            expect (up.fxTarget == Target::action (Action::StompSwitch) && up.binding.number == 60);
            mapping.setTarget (mapping.findBoardEntry (BoardSlot::A), Target::action (Action::StompSwitch), BoardMode::Pedalboard);
            mapping.fromVar (mapping.toVar());
            expect (mapping.getEntry (mapping.findBoardEntry (BoardSlot::A)).fxTarget == Target::action (Action::StompSwitch));
            auto table = BoardStomps::appFromVar ({});
            table[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::BankDown] = BoardStomps::pedalCode (PedalAim::DelayTime);
            expect (BoardStomps::appFromVar (BoardStomps::appToVar (table)) == table);
        }

        beginTest ("Upgrade factory F1 and A holds once, retaining learned controls and later edits");
        {
            MidiMapping mapping;
            mapping.fromVar (juce::JSON::parse (R"({"profile":"loopmind-12","entries":[
                {"board":"function1","target":"addTrack","fxTarget":"stompSwitch","loopHold":"undo","fxHold":"undoLive","valid":true,"type":1,"channel":1,"number":50},
                {"board":"a","target":"cycleTrack1","fxTarget":"cycle","loopHold":"undoTrack1","fxHold":"","valid":true,"type":1,"channel":1,"number":61}]})"));
            const auto f1 = mapping.getEntry (mapping.findBoardEntry (BoardSlot::Function1));
            const auto a = mapping.getEntry (mapping.findBoardEntry (BoardSlot::A));
            expect (f1.loopHold == Action::Count && f1.fxHold == Action::Count && f1.binding.number == 50);
            expect (a.loopHold == Action::UndoTrack1 && a.fxHold == Action::UndoLive && a.binding.number == 61);
            mapping.setHold (mapping.findBoardEntry (BoardSlot::A), Action::Count, BoardMode::Pedalboard);
            mapping.fromVar (mapping.toVar());
            expect (mapping.getEntry (mapping.findBoardEntry (BoardSlot::A)).fxHold == Action::Count);
        }

        beginTest ("A records immediately, closes press-to-press and overdubs the live track");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            engine.setBoardMode (BoardMode::Pedalboard);
            rig.post (Command::Type::Select, 1, 0);   // track 2 is live
            rig.block (1);

            ccAt (rig, 28, 127);
            const auto firstPress = rig.clock - 1;
            expect (rig.state (1, 0) == ClipState::Recording);
            rig.run (700);
            ccAt (rig, 28, 0);
            expect (rig.state (1, 0) == ClipState::Recording);
            rig.run (700);
            ccAt (rig, 28, 127);
            const auto secondPress = rig.clock - 1;
            expect (rig.state (1, 0) == ClipState::Playing);
            ccAt (rig, 28, 0);
            expectEquals (rig.length (1, 0), secondPress - firstPress);
            expect (rig.state (0, 0) == ClipState::Empty);   // the live track only

            press (rig, 28);   // overdub a layer...
            expect (rig.state (1, 0) == ClipState::Overdubbing);
            rig.run (300);
            press (rig, 28);   // ...and close it
            expect (rig.state (1, 0) == ClipState::Playing);
            expectEquals (rig.slot (1, 0).layerCount.load(), 2);

            Engine::UiRequest request;
            while (engine.popUiRequest (request)) {}
            hold (rig, 28);   // HOLD A undoes the live layer
            rig.run (10);
            expectEquals (rig.slot (1, 0).layerCount.load(), 1);
            expect (engine.fbv().pedalAim() == PedalAim::Wah);
            bool aimed = false;
            while (engine.popUiRequest (request))
                aimed = aimed || request.effect == Engine::kPedalAimEffect;
            expect (! aimed);
            hold (rig, 28);   // one layer left: the hold clears the track
            expect (rig.state (1, 0) == ClipState::Empty);

            press (rig, 21);   // TAP FUNCTION 2: back to LOOPER, as in LOOPER it goes to PEDALBOARD
            expect (engine.fbv().mode() == BoardMode::Loop);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("PEDALBOARD A is the shared press cycle: MUTE mutes / unmutes the playing live loop, OVERDUB overdubs");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            engine.setPressMode (PressMode::Mute);
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            engine.setBoardMode (BoardMode::Pedalboard);
            rig.post (Command::Type::Select, 1, 0);   // track 2 is live
            rig.block (1);

            press (rig, 28);   // record
            rig.run (400);
            press (rig, 28);   // close
            expect (rig.state (1, 0) == ClipState::Playing);
            press (rig, 28);   // MUTE: the loop keeps playing, muted
            expect (rig.state (1, 0) == ClipState::Playing);
            expect (engine.trackParams (1).mute.load());
            press (rig, 28);   // unmute
            expect (rig.state (1, 0) == ClipState::Playing);
            expect (! engine.trackParams (1).mute.load());
            expectEquals (rig.slot (1, 0).layerCount.load(), 1);

            engine.setPressMode (PressMode::Overdub);
            press (rig, 28);   // OVERDUB: a layer, as in 1.1.0
            expect (rig.state (1, 0) == ClipState::Overdubbing);
            rig.run (300);
            press (rig, 28);
            expect (rig.state (1, 0) == ClipState::Playing);
            expectEquals (rig.slot (1, 0).layerCount.load(), 2);
            expect (! engine.trackParams (1).mute.load());
            expect (engine.fbv().mode() == BoardMode::Pedalboard);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("custom pedal target GAIN: the WAH position sets Drive 1's drive 0-36 dB; VOL stays volume; again: back to the wah");
        {
            Board board;
            auto& engine = board.engine;
            auto& controller = board.controller;
            board.pedal (34, 64);   // WAH position: the wah plays
            expect (board.on (TrackSlot::Wah));
            const auto drive1 = board.on (TrackSlot::Drive1);
            board.engine.postAction (Action::AimPedalGain); board.rig.block (1); board.controller.update();   // Custom Gain
            expect (board.aim() == PedalAim::Gain);
            expect (! board.on (TrackSlot::Wah), "the wah is out while the pedal is aimed elsewhere");
            expect (board.on (TrackSlot::Drive1) == drive1);   // GAIN only aims: TAP switches Drive 1
            expectEquals (controller.stompState (BoardStomps::pedalCode (PedalAim::Gain)), 1);
            const auto wah = board.value (TrackSlot::Wah, 0);
            board.pedal (34, 127);
            expectWithinAbsoluteError (board.value (TrackSlot::Drive1, DriveParam::Drive), 36.0f, 0.01f);
            board.pedal (34, 0);
            expectWithinAbsoluteError (board.value (TrackSlot::Drive1, DriveParam::Drive), 0.0f, 0.01f);
            board.pedal (34, 127);
            expectEquals (board.value (TrackSlot::Wah, 0), wah);
            expectEquals (controller.pedalReadout().target, juce::String ("GAIN"));
            expectEquals (controller.pedalReadout().value, juce::String ("36.0 dB"));

            board.pedal (35, 0);   // VOL position: the input volume, the drive stays
            board.rig.run (300);
            expectWithinAbsoluteError (engine.getInputPedalGain(), 0.0f, 1.0e-6f);
            expectWithinAbsoluteError (board.value (TrackSlot::Drive1, DriveParam::Drive), 36.0f, 0.01f);
            expectEquals (controller.pedalReadout().target, juce::String ("VOL"));
            board.pedal (35, 127);
            board.pedal (34, 127);   // back in WAH: still GAIN, the wah stays out
            expect (! board.on (TrackSlot::Wah));

            board.engine.postAction (Action::AimPedalGain); board.rig.block (1); board.controller.update();   // Custom Gain again: released, the pedal is the wah again
            expect (board.aim() == PedalAim::Wah);
            expect (board.on (TrackSlot::Wah));
            board.pedal (34, 100);
            expectWithinAbsoluteError (board.value (TrackSlot::Wah, 0), 100.0f / 127.0f, 0.01f);
            expectWithinAbsoluteError (board.value (TrackSlot::Drive1, DriveParam::Drive), 36.0f, 0.01f);
            expectEquals (controller.pedalReadout().target, juce::String ("WAH"));

            // the screen aims the pedal as the switch does
            controller.toggleStomp (BoardStomps::pedalCode (PedalAim::Gain));
            board.rig.block (1);
            controller.update();
            expect (board.aim() == PedalAim::Gain);
            expectEquals (board.rig.callbackAllocations, 0LL);
        }

        beginTest ("pedal target DLY TIME (BANK UP): the WAH position sets the delay time 100-800 ms; GAIN and DLY TIME take over from each other");
        {
            Board board;
            auto& controller = board.controller;
            board.pedal (34, 64);
            const auto delayOn = board.on (TrackSlot::Delay);
            board.tap (22);   // BANK UP
            expect (board.aim() == PedalAim::DelayTime);
            board.pedal (34, 0);
            expectWithinAbsoluteError (board.value (TrackSlot::Delay, DelayParam::Time), 100.0f, 0.01f);
            board.pedal (34, 127);
            expectWithinAbsoluteError (board.value (TrackSlot::Delay, DelayParam::Time), 800.0f, 0.01f);
            board.pedal (34, 64);
            expectWithinAbsoluteError (board.value (TrackSlot::Delay, DelayParam::Time), 100.0f + 700.0f * 64.0f / 127.0f, 0.01f);
            expect (board.on (TrackSlot::Delay) == delayOn);   // the delay is not switched
            expectEquals (controller.pedalReadout().target, juce::String ("DLY TIME"));
            expectEquals (controller.pedalReadout().value, juce::String ("453 ms"));

            board.engine.postAction (Action::AimPedalGain); board.rig.block (1); board.controller.update();   // GAIN: aimed from DLY TIME (not a release)
            expect (board.aim() == PedalAim::Gain);
            board.pedal (34, 127);
            expectWithinAbsoluteError (board.value (TrackSlot::Delay, DelayParam::Time), 100.0f + 700.0f * 64.0f / 127.0f, 0.01f);
            board.tap (22);
            expect (board.aim() == PedalAim::DelayTime);
            board.tap (22);   // released
            expect (board.aim() == PedalAim::Wah);
            expect (board.on (TrackSlot::Wah));
            expectEquals (board.rig.callbackAllocations, 0LL);
        }

        beginTest ("pedal target WHAMMY (FUNCTION 1): on and swept by the pedal, the wah off; WAH turns it off; again: back to the wah");
        {
            Board board;
            auto& engine = board.engine;
            auto& controller = board.controller;
            board.pedal (34, 64);
            expect (board.on (TrackSlot::Wah) && ! board.on (TrackSlot::Whammy));
            board.tap (20);   // FUNCTION 1 (immediate)
            expect (board.aim() == PedalAim::Whammy);
            expect (board.on (TrackSlot::Whammy));
            expect (! board.on (TrackSlot::Wah));
            expectEquals (controller.stompState (BoardStomps::pedalCode (PedalAim::Whammy)), 1);
            const auto wah = board.value (TrackSlot::Wah, 0);
            board.pedal (34, 127);
            expectWithinAbsoluteError (board.value (TrackSlot::Whammy, WhammyParam::Pedal), 1.0f, 0.01f);
            expectEquals (board.value (TrackSlot::Wah, 0), wah);
            expectEquals (controller.pedalReadout().target, juce::String ("WHAMMY"));

            // a switch aimed at the WAH: the Whammy off, the wah back
            engine.setStompAssignment (BoardMode::Pedalboard, BoardSlot::B, BoardStomps::pedalCode (PedalAim::Wah));
            board.tap (29);
            expect (board.aim() == PedalAim::Wah);
            expect (! board.on (TrackSlot::Whammy));
            expect (board.on (TrackSlot::Wah));
            board.pedal (34, 20);
            expectWithinAbsoluteError (board.value (TrackSlot::Wah, 0), 20.0f / 127.0f, 0.01f);

            board.tap (20);   // WHAMMY on again: the wah off
            expect (board.on (TrackSlot::Whammy) && ! board.on (TrackSlot::Wah));
            board.tap (20);   // WHAMMY again: released, the Whammy off and the pedal is the wah
            expect (board.aim() == PedalAim::Wah);
            expect (! board.on (TrackSlot::Whammy));
            expect (board.on (TrackSlot::Wah));
            expectEquals (controller.stompState (BoardStomps::pedalCode (PedalAim::Whammy)), 0);

            board.tap (20);
            board.pedal (35, 40);
            expect (! board.on (TrackSlot::Whammy));
            expect (board.controller.pedalReadout().target == "VOL");
            board.pedal (34, 62);
            expect (board.on (TrackSlot::Whammy));
            board.tap (22);
            expect (board.aim() == PedalAim::DelayTime && ! board.on (TrackSlot::Whammy));
            board.tap (22);
            expect (board.on (TrackSlot::Wah));
            expect (isTrackChain (board.project.inputFx));
            expectEquals (board.rig.callbackAllocations, 0LL);
        }

        beginTest ("PEDALBOARD STOMP-REVERB hold fires once at 600 ms, without a stomp on either edge; A-D have no hold");
        {
            Board board;
            auto& rig = board.rig;
            auto& engine = board.engine;
            for (int n = 0; n < 4; ++n)
            {
                const auto code = engine.stompAssignment (BoardMode::Pedalboard, BoardStomps::kQuickSlots[(size_t) n]);
                board.controller.update();
                const auto before = board.controller.stompState (code);
                Engine::UiRequest request;
                ccAt (rig, 24 + n, 127);
                rig.run (598);
                expect (! engine.popUiRequest (request));
                rig.block (1);
                expect (engine.popUiRequest (request));
                expectEquals (request.effect, Engine::kPresetSwitchEffect);
                expectEquals (request.instance, n);
                expectEquals (request.track, 0);
                rig.run (700);
                ccAt (rig, 24 + n, 0);
                expect (! engine.popUiRequest (request));
                board.controller.update();
                expectEquals (board.controller.stompState (code), before, BoardStomps::name (code));
            }
            // HOLD B: its effect switched on the press, no preset recalled
            const auto phaser = board.controller.stompState (TrackSlot::Phaser);
            ccAt (rig, 29, 127);
            board.controller.update();
            expectEquals (board.controller.stompState (TrackSlot::Phaser), 1 - phaser);
            rig.run (700);
            ccAt (rig, 29, 0);
            Engine::UiRequest request;
            while (engine.popUiRequest (request))
                expect (request.effect != Engine::kPresetSwitchEffect);
            board.controller.update();
            expectEquals (board.controller.stompState (TrackSlot::Phaser), 1 - phaser);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("PEDALBOARD: NextPreset / HOLD BANK DOWN steps the live track's preset and wraps; no stomp flips, the pedal stays aimed");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            ProjectInfo project;
            ProjectIO::installTrackChains (engine, project);
            BoardController controller (engine, project, juce::File());
            controller.loadStartupSound();   // Clean = preset 1
            rig.block (1);
            controller.update();
            engine.setBoardMode (BoardMode::Pedalboard);
            const auto& factory = FxPresets::factory();
            expectEquals (controller.presetPosition(), 0);

            engine.postAction (Action::NextPreset); rig.block (1);
            controller.update();
            expectEquals (controller.soundName(), juce::String (factory[1].name));
            expectEquals (controller.presetPosition(), 1);
            expect (project.inputFx == factory[1].stack);
            expectEquals (controller.stompState (TrackSlot::AutoFunk), factory[1].stack[TrackSlot::AutoFunk].bypassed ? 0 : 1);
            expect (engine.fbv().pedalAim() == PedalAim::Wah);   // the hold did not aim GAIN

            hold (rig, 23);
            hold (rig, 23);   // below the first: the last
            controller.update();
            expectEquals (controller.presetPosition(), (int) factory.size() - 1);
            expectEquals (controller.soundName(), juce::String (factory.back().name));
            engine.postAction (Action::NextPreset); rig.block (1);   // and up past the last: the first again
            controller.update();
            expectEquals (controller.presetPosition(), 0);
            expect (engine.fbv().pedalAim() == PedalAim::Wah);
            expect (engine.fbv().mode() == BoardMode::Pedalboard);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("LOOPER: STOMP / MOD / DELAY / REVERB select scenes 1-4 without changing the live sound");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            ProjectInfo project;
            ProjectIO::installTrackChains (engine, project);
            BoardController controller (engine, project, juce::File());
            controller.loadStartupSound();
            rig.block (1);
            controller.update();
            expect (engine.fbv().mode() == BoardMode::Loop);
            for (int n = 0; n < 4; ++n)
            {
                expectEquals (engine.stompAssignment (BoardMode::Loop, BoardStomps::kQuickSlots[(size_t) n]), BoardStomps::sceneCode (n));
                press (rig, 24 + n);
                controller.update();
                expectEquals (engine.transport().selectedScene.load(), n);
                expectEquals (controller.stompState (BoardStomps::sceneCode (n)), 1);
                expectEquals (controller.soundName(), FxPresets::factory()[0].name);
            }
            engine.setStompAssignment (BoardMode::Loop, BoardSlot::Stomp, TrackSlot::Phaser);
            const auto drive = controller.stompState (TrackSlot::Drive1);
            const auto phaser = controller.stompState (TrackSlot::Phaser);
            press (rig, 24);
            controller.update();
            expectEquals (controller.stompState (TrackSlot::Phaser), 1 - phaser);
            expectEquals (controller.stompState (TrackSlot::Drive1), drive);
            expectEquals (engine.stompAssignment (BoardMode::Pedalboard, BoardSlot::Stomp), (int) TrackSlot::Tremolo);   // per mode
            expect (rig.state (0, 0) == ClipState::Empty);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("LOOPER: HOLD STOMP recalls preset 1 of the page and launches no scene; a tap launches scene 1 on the release");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            expect (engine.fbv().mode() == BoardMode::Loop);
            expect (engine.mapping().factoryEntry (BoardSlot::Stomp).loopHold == Action::PagePreset1);
            press (rig, 25);   // MODULATION: scene 2
            expectEquals (engine.transport().selectedScene.load(), 1);
            Engine::UiRequest request;
            while (engine.popUiRequest (request)) {}

            ccAt (rig, 24, 127);   // HOLD STOMP
            rig.run (598);
            expect (! engine.popUiRequest (request));
            expectEquals (engine.transport().selectedScene.load(), 1);
            rig.block (1);
            expect (engine.popUiRequest (request));   // at 600 ms, while still down
            expectEquals (request.effect, Engine::kPresetSwitchEffect);
            expectEquals (request.instance, 0);
            ccAt (rig, 24, 0);
            rig.block (1);
            expectEquals (engine.transport().selectedScene.load(), 1);   // the release after the hold launches nothing
            expect (! engine.popUiRequest (request));

            ccAt (rig, 24, 127);   // a tap: nothing on the press, scene 1 on the release
            rig.block (1);
            expectEquals (engine.transport().selectedScene.load(), 1);
            ccAt (rig, 24, 0);
            rig.block (1);
            expectEquals (engine.transport().selectedScene.load(), 0);
            while (engine.popUiRequest (request))
                expect (request.effect != Engine::kPresetSwitchEffect);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("the board mode and every switch's effect persist in the app settings");
        {
            auto table = BoardStomps::defaults();
            table[(size_t) BoardMode::Loop][(size_t) BoardSlot::Stomp] = TrackSlot::Phaser;
            table[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::A] = BoardStomps::kPluginBase + 2;
            table[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::BankDown] = BoardStomps::kNone;
            table[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::Tap] = BoardStomps::pedalCode (PedalAim::Wah);
            expect (BoardStomps::fromVar (BoardStomps::toVar (table)) == table);
            expect (BoardStomps::fromVar ({}) == BoardStomps::defaults());

            AppSettings settings;
            expect (settings.boardMode == BoardMode::Loop);
            settings.boardMode = BoardMode::Pedalboard;
            settings.boardStomps = table;
            const auto file = juce::File::createTempFile (".json");
            expect (settings.save (file));
            AppSettings restored;
            expect (restored.load (file));
            file.deleteFile();
            expect (restored.boardMode == BoardMode::Pedalboard);
            expect (restored.boardStomps == table);

            Rig rig (1000, 4);
            rig.engine->setBoardMode (restored.boardMode);
            rig.engine->setStompAssignments (restored.boardStomps);
            expect (rig.engine->fbv().mode() == BoardMode::Pedalboard);
            expect (rig.engine->stompAssignments() == table);
            expectEquals (rig.engine->stompAssignment (BoardMode::Pedalboard, BoardSlot::A), BoardStomps::kPluginBase + 2);
            expectEquals (BoardStomps::name (BoardStomps::kPluginBase + 2), juce::String ("Plugin 3"));
        }

        beginTest ("1.1.0 settings: PEDALBOARD switches still on the 1.1.0 defaults take the Logic layout, edited ones stay");
        {
            // LoopMind 1.1.0 saved every switch, with no "layout"
            const auto saved = juce::JSON::parse (R"({"looper":{"stomp":"phaser","modulation":"drive2","delay":"delay","reverb":"reverb"},)"
                R"("pedalboard":{"a":"drive1","b":"reverb","c":"phaser","d":"tremolo","stomp":"compressor","modulation":"none",)"
                R"("delay":"delay","reverb":"plugin1","bankUp":"autoFunk","bankDown":"whammy"}})");
            const auto table = BoardStomps::fromVar (saved);
            const auto pedalboard = [&table] (BoardSlot slot) { return table[(size_t) BoardMode::Pedalboard][(size_t) slot]; };
            const auto logic = [] (BoardSlot slot) { return BoardStomps::defaultFor (BoardMode::Pedalboard, slot); };
            for (const auto slot : { BoardSlot::A, BoardSlot::C, BoardSlot::D, BoardSlot::Stomp, BoardSlot::Delay,
                                     BoardSlot::BankUp, BoardSlot::BankDown, BoardSlot::Function1, BoardSlot::Tap })
                expectEquals (pedalboard (slot), logic (slot), slotLabelText (slot));   // 1.1.0 default (or not saved): the new one
            expectEquals (pedalboard (BoardSlot::A), (int) TrackSlot::AutoFunk);
            expectEquals (pedalboard (BoardSlot::BankUp), BoardStomps::pedalCode (PedalAim::Gain));
            expectEquals (pedalboard (BoardSlot::B), (int) TrackSlot::Reverb);            // edited: kept
            expectEquals (pedalboard (BoardSlot::Modulation), BoardStomps::kNone);        // edited: kept
            expectEquals (pedalboard (BoardSlot::Reverb), BoardStomps::kPluginBase);      // edited: kept
            expectEquals (table[(size_t) BoardMode::Loop][(size_t) BoardSlot::Stomp], (int) TrackSlot::Phaser);   // LOOPER edited: kept
            expectEquals (table[(size_t) BoardMode::Loop][(size_t) BoardSlot::Modulation], BoardStomps::sceneCode (1));   // on its 1.1.0 effect: the scene

            // saved again, it is the new layout: a switch set to a 1.1.0 default now stays
            auto edited = table;
            edited[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::A] = TrackSlot::Drive1;
            const auto again = BoardStomps::toVar (edited);
            expectEquals (again.getProperty ("layout", {}).toString(), juce::String ("logic-scenes"));
            expect (BoardStomps::fromVar (again) == edited);

            // through the settings file
            const auto file = juce::File::createTempFile (".json");
            auto* root = new juce::DynamicObject();
            root->setProperty ("boardStomps", saved);
            expect (file.replaceWithText (juce::JSON::toString (juce::var (root))));
            AppSettings restored;
            expect (restored.load (file));
            file.deleteFile();
            expect (restored.boardStomps == BoardStomps::appFromVar (saved));
        }

        beginTest ("settings: a 3.5.0 board table keeps its scenes, and a later version's ids survive a save");
        {
            const auto compact = [] (const juce::var& v) { return juce::JSON::toString (v, juce::JSON::FormatOptions{}.withSpacing (juce::JSON::Spacing::none)); };
            const auto throughSettings = [&compact] (const juce::String& board, BoardStomps::Table* loaded = nullptr)
            {
                const auto file = juce::File::createTempFile (".json");
                file.replaceWithText (R"({"boardStomps":)" + board + "}");
                AppSettings settings;
                settings.load (file);
                if (loaded != nullptr)
                    *loaded = settings.boardStomps;
                settings.save (file);
                const auto saved = compact (juce::JSON::parse (file).getProperty ("boardStomps", {}));
                file.deleteFile();
                return saved;
            };
            // as LoopMind 3.5.0 saved it: the scenes moved around LOOPER's quick switches
            const juce::String board350 =
                R"({"layout":"logic-scenes","looper":{"stomp":"scene3","modulation":"scene1","delay":"scene4","reverb":"scene2"},)"
                R"("pedalboard":{"bankUp":"pedalGain","bankDown":"pedalDelayTime","function1":"pedalWhammy","stomp":"tremolo",)"
                R"("modulation":"chorus","delay":"delay","reverb":"reverb","a":"reverb","b":"phaser","c":"compressor","d":"drive2","tap":"drive1"}})";
            BoardStomps::Table loaded {};
            const auto upgraded = throughSettings (board350, &loaded);
            expectEquals (throughSettings (upgraded), upgraded);
            expectEquals (loaded[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::BankUp], BoardStomps::pedalCode (PedalAim::DelayTime));
            expectEquals (loaded[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::BankDown], (int) TrackSlot::AutoFunk);
            expectEquals (loaded[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::A], (int) TrackSlot::Reverb);
            expectEquals (loaded[(size_t) BoardMode::Loop][(size_t) BoardSlot::Stomp], BoardStomps::sceneCode (2));
            expectEquals (loaded[(size_t) BoardMode::Loop][(size_t) BoardSlot::Reverb], BoardStomps::sceneCode (1));
            // a later LoopMind's table: its layout, ids and sections are saved back as they were
            const juce::String later =
                R"({"layout":"logic-scenes-2","looper":{"stomp":"scene7","modulation":"scene1","delay":"delay","reverb":"sceneNext"},)"
                R"("pedalboard":{"bankUp":"pedalGain","bankDown":"pedalDelayTime","function1":"pedalWhammy","stomp":"tremolo",)"
                R"("modulation":"chorus","delay":"delay","reverb":"reverb","a":"autoFunk","b":"phaser","c":"compressor","d":"drive2","tap":"drive1"},)"
                R"("fcb":{"switch1":"scene6"}})";
            expectEquals (throughSettings (later), later);
        }
    }

    static juce::String slotLabelText (BoardSlot slot) { return boardSlotInfo (slot).id; }
};

BoardKeysTest boardKeysTest;
FbvTwoModesTest fbvTwoModesTest;

//==============================================================================
/** Preset pages are shared by PEDALBOARD holds and custom preset assignments. */
class LooperPresetsTest : public juce::UnitTest
{
public:
    LooperPresetsTest() : juce::UnitTest ("LooperPresets", "MIDI") {}

    static juce::File makeFolder()
    {
        auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                          .getNonexistentChildFile ("LoopMindLooperPresets_", "");
        folder.createDirectory();
        return folder;
    }

    void runTest() override
    {
        const auto root = makeFolder();
        const auto folder = root.getChildFile ("presets");
        beginTest ("two user presets saved (page 2), one by 1.7.0 with its switch table");
        {
            // two user presets: page 2 holds them (slots 3 and 4 empty). "Mine B" was saved by
            // 1.7.0 with its switch table: LOOPER's quick switches on Drive 1 ... Reverb
            juce::String error;
            auto mineA = FxPresets::factory()[1].stack;
            mineA[(size_t) TrackSlot::Phaser].bypassed = false;
            auto mineB = FxPresets::factory()[2].stack;
            mineB[(size_t) TrackSlot::Chorus].bypassed = false;
            const auto oldBoard = juce::JSON::parse (R"({"layout":"logic","looper":{"stomp":"drive1","modulation":"drive2","delay":"delay","reverb":"reverb"}})");
            expect (FxPresets::saveUser (folder, "Mine A", mineA, error), error);
            expect (FxPresets::saveUser (folder, "Mine B", mineB, error, nullptr, {}, oldBoard), error);
        }

        const auto holdPreset = [] (Rig& rig, int n)
        {
            ccAt (rig, 24 + n, 127);   // STOMP-REVERB
            rig.run (650);
            ccAt (rig, 24 + n, 0);
        };
        beginTest ("PEDALBOARD: hold STOMP-REVERB for the page's presets, leaving other tracks untouched");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            ProjectInfo project;
            ProjectIO::installTrackChains (engine, project);
            BoardController controller (engine, project, folder);
            controller.loadStartupSound();
            rig.block (1);
            controller.update();
            engine.setBoardMode (BoardMode::Pedalboard);
            expectEquals (controller.presetPageCount(), 2);
            expectEquals (controller.presetPage(), 0);
            const auto otherTrack = project.trackFx[1];
            for (int n = 0; n < 4; ++n)
            {
                holdPreset (rig, n);
                controller.update();
                expectEquals (controller.presetPosition(), n);
                expectEquals (controller.soundName(), FxPresets::factory()[(size_t) n].name);
                for (int other = 0; other < 4; ++other)
                    expectEquals (controller.stompState (BoardStomps::presetCode (other)), other == n ? 1 : 0);
                expectEquals (controller.stompName (BoardStomps::presetCode (n)), FxPresets::factory()[(size_t) n].name);
                // the cached page the views read: names, and the switch holding the live preset marked
                const auto& slots = controller.presetSlots();
                expectEquals (slots.selected, n);
                expectEquals (slots.current, n);
                for (int other = 0; other < 4; ++other)
                    expectEquals (slots.name[(size_t) other], FxPresets::factory()[(size_t) other].name);
                expectEquals (PresetPage::holdText (slots, n), "H: " + PresetPage::marker() + FxPresets::factory()[(size_t) n].name);
                expectEquals (PresetPage::holdText (slots, (n + 1) % 4), "H: " + FxPresets::factory()[(size_t) ((n + 1) % 4)].name);
            }
            expect (project.trackFx[1] == otherTrack, "only the live track changes");
            expect (rig.state (0, 0) == ClipState::Empty);
            expectEquals (engine.transport().selectedTrack.load(), 0);
            expect (engine.fbv().mode() == BoardMode::Pedalboard);

            // the page's presets: the screen pages, the switches follow
            controller.setPresetPage (1);
            expectEquals (controller.stompName (BoardStomps::presetCode (0)), juce::String ("Mine A"));
            {
                // paged away from the live preset (Ambient, page 1): names follow the page, nothing is marked
                const auto& slots = controller.presetSlots();
                expectEquals (slots.page, 1);
                expectEquals (slots.selected, -1);
                expect (slots.currentElsewhere());
                expectEquals (slots.currentPage(), 0);
                expectEquals (PresetPage::holdText (slots, 0), juce::String ("H: Mine A"));
                expectEquals (PresetPage::holdText (slots, 2), juce::String ("H: preset 3"));
            }
            expectEquals (controller.stompState (BoardStomps::presetCode (2)), -1);
            expectEquals (controller.stompName (BoardStomps::presetCode (2)), juce::String ("no preset"));
            holdPreset (rig, 0);
            controller.update();
            expectEquals (controller.soundName(), juce::String ("Mine A"));
            expectEquals (controller.presetPage(), 1);
            expectEquals (controller.stompState (BoardStomps::presetCode (0)), 1);
            expectEquals (controller.presetSlots().selected, 0);
            expectEquals (controller.presetSlots().current, 4);

            // a preset saved by 1.7.0 with LOOPER's quick effects: recalling it keeps the scene switches
            holdPreset (rig, 1);
            controller.update();
            expectEquals (controller.soundName(), juce::String ("Mine B"));
            for (int n = 0; n < 4; ++n)
                expectEquals (engine.stompAssignment (BoardMode::Loop, BoardStomps::kQuickSlots[(size_t) n]), BoardStomps::sceneCode (n));

            // the page follows the preset the live track plays (a step from PEDALBOARD's hold BANK)
            controller.stepPreset (1);   // wraps to Clean
            controller.update();
            expectEquals (controller.presetPosition(), 0);
            expectEquals (controller.presetPage(), 0);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("PEDALBOARD: an empty preset slot changes nothing and says how to save one");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            ProjectInfo project;
            ProjectIO::installTrackChains (engine, project);
            BoardController controller (engine, project, folder);
            engine.setBoardMode (BoardMode::Pedalboard);
            juce::StringArray messages;
            controller.onStatus = [&messages] (const juce::String& m) { messages.add (m); };
            controller.loadStartupSound();
            rig.block (1);
            controller.update();
            controller.setPresetPage (1);
            holdPreset (rig, 0);
            controller.update();
            const auto stack = project.inputFx;
            const auto table = engine.stompAssignments();
            int changes = 0;
            controller.onFxChanged = [&changes] { ++changes; };
            messages.clear();
            holdPreset (rig, 2);   // DELAY: slot 3 of page 2, empty
            controller.update();
            holdPreset (rig, 3);   // REVERB: slot 4, empty
            controller.update();
            expectEquals (changes, 0);
            expect (project.inputFx == stack);
            expect (engine.stompAssignments() == table);
            expectEquals (controller.soundName(), juce::String ("Mine A"));
            expectEquals (controller.presetPage(), 1);
            expectEquals (messages.size(), 2);
            expect (messages[0].contains ("No preset 3") && messages[0].contains ("Save preset"), messages[0]);
            expect (rig.state (0, 0) == ClipState::Empty);
            expectEquals (rig.callbackAllocations, 0LL);

            // the screen's click on an empty preset switch is the same
            controller.toggleStomp (BoardStomps::presetCode (3));
            expectEquals (changes, 0);
            // with no presets at all (no factory list is never the case, but an out-of-range slot) nothing happens
            controller.recallPresetAt (999);
            controller.recallPresetSwitch (7);
            expect (project.inputFx == stack);
        }

        beginTest ("PEDALBOARD taps keep their effects and custom assignments");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            ProjectInfo project;
            ProjectIO::installTrackChains (engine, project);
            BoardController controller (engine, project, folder);
            controller.loadStartupSound();
            rig.block (1);
            controller.update();
            engine.setBoardMode (BoardMode::Pedalboard);
            for (const auto slot : BoardStomps::kPedalboardSlots)
                expect (! BoardStomps::isPreset (engine.stompAssignment (BoardMode::Pedalboard, slot)));
            const std::pair<int, int> middle[] { { 24, TrackSlot::Tremolo }, { 25, TrackSlot::Chorus },
                                                { 26, TrackSlot::Delay }, { 27, TrackSlot::Reverb } };
            for (const auto& [cc, code] : middle)
            {
                const auto before = controller.stompState (code);
                const auto position = controller.presetPosition();
                press (rig, cc);
                controller.update();
                expectEquals (controller.stompState (code), 1 - before, BoardStomps::name (code));
                const auto after = controller.presetPosition();
                expect (after == position || after == -1, "no preset recalled");   // an edited sound is "Custom"
            }
            expectEquals (engine.stompAssignment (BoardMode::Pedalboard, BoardSlot::Stomp), (int) TrackSlot::Tremolo);
            expectEquals (engine.stompAssignment (BoardMode::Loop, BoardSlot::Stomp), BoardStomps::sceneCode (0));
            // the mapping is as in 1.7.0: STOMP's action in both modes is the switch's assignment
            expect (defaultBoardTarget (BoardSlot::Stomp, BoardMode::Loop) == Target::action (Action::StompSwitch));
            expect (defaultBoardTarget (BoardSlot::Stomp, BoardMode::Pedalboard) == Target::action (Action::StompSwitch));
            // HOLD STOMP / MODULATION / DELAY / REVERB: preset 1-4 of the page, in both modes
            for (auto mode : { BoardMode::Loop, BoardMode::Pedalboard })
            {
                expect (defaultBoardHold (BoardSlot::Stomp, mode) == Action::PagePreset1);
                expect (defaultBoardHold (BoardSlot::Modulation, mode) == Action::PagePreset2);
                expect (defaultBoardHold (BoardSlot::Delay, mode) == Action::PagePreset3);
                expect (defaultBoardHold (BoardSlot::Reverb, mode) == Action::PagePreset4);
            }
            expect (tapWaitsForRelease (Action::PagePreset1) && tapWaitsForRelease (Action::PagePreset4));
            // a preset switch also works on a PEDALBOARD switch, if one is set to it
            engine.setStompAssignment (BoardMode::Pedalboard, BoardSlot::B, BoardStomps::presetCode (2));
            press (rig, 29);
            controller.update();
            expectEquals (controller.soundName(), FxPresets::factory()[2].name);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("3.4 defaults migrate once while edited switch assignments, actions and learned CCs survive");
        {
            const auto saved = juce::JSON::parse (R"({"layout":"logic-presets","looper":{"stomp":"preset1","modulation":"preset4","delay":"delay","reverb":"preset4"},"pedalboard":{"a":"phaser"}})");
            auto table = BoardStomps::fromVar (saved);
            auto& loop = table[(size_t) BoardMode::Loop];
            expectEquals (loop[(size_t) BoardSlot::Stomp], BoardStomps::sceneCode (0));
            expectEquals (loop[(size_t) BoardSlot::Modulation], BoardStomps::presetCode (3));
            expectEquals (loop[(size_t) BoardSlot::Delay], (int) TrackSlot::Delay);
            expectEquals (loop[(size_t) BoardSlot::Reverb], BoardStomps::sceneCode (3));
            expectEquals (table[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::A], (int) TrackSlot::Phaser);
            loop[(size_t) BoardSlot::Stomp] = BoardStomps::presetCode (0);
            expect (BoardStomps::fromVar (BoardStomps::toVar (table)) == table);

            MidiMapping mapping;
            mapping.fromVar (juce::JSON::parse (R"({"profile":"loopmind-7","entries":[
                {"board":"a","target":"cycleTrack1","fxTarget":"stompSwitch","fxHold":"","valid":true,"type":1,"channel":1,"number":51},
                {"board":"b","target":"cycleTrack2","fxTarget":"stompSwitch","fxHold":"undo","valid":true,"type":1,"channel":1,"number":52},
                {"board":"bankUp","target":"pageSwitchesUp","loopHold":"toggleSwitchMode","valid":true,"type":1,"channel":1,"number":53}]})"));
            const auto entry = [&] (BoardSlot slot) { return mapping.getEntry (mapping.findBoardEntry (slot)); };
            expectEquals ((int) entry (BoardSlot::A).binding.number, 51);
            expect (entry (BoardSlot::A).fxHold == Action::UndoLive);   // A now holds for undo
            expect (entry (BoardSlot::B).fxHold == Action::Undo);
            expect (entry (BoardSlot::BankUp).loopHold == Action::ToggleSceneSwitch);   // the A-D mode hold goes (loopmind-8); the scene switch comes (loopmind-10)
            mapping.setHold (mapping.findBoardEntry (BoardSlot::A), Action::PagePreset1, BoardMode::Pedalboard);
            mapping.fromVar (mapping.toVar());
            expect (entry (BoardSlot::A).fxHold == Action::PagePreset1);   // set in loopmind-9: kept
        }

        beginTest ("loopmind-8 -> 9: the preset holds move from PEDALBOARD A-D to STOMP-REVERB; edited holds stay");
        {
            MidiMapping mapping;
            mapping.fromVar (juce::JSON::parse (R"({"profile":"loopmind-8","entries":[
                {"board":"a","target":"cycleTrack1","fxTarget":"stompSwitch","loopHold":"undoTrack1","fxHold":"pagePreset1","valid":true,"type":1,"channel":1,"number":51},
                {"board":"b","target":"cycleTrack2","fxTarget":"stompSwitch","loopHold":"undoTrack2","fxHold":"undo","valid":true,"type":1,"channel":1,"number":52},
                {"board":"c","target":"cycleTrack3","fxTarget":"stompSwitch","loopHold":"undoTrack3","fxHold":"pagePreset4","valid":true,"type":1,"channel":1,"number":53},
                {"board":"stomp","target":"stompSwitch","fxTarget":"stompSwitch","loopHold":"","fxHold":"","valid":true,"type":1,"channel":1,"number":54},
                {"board":"modulation","target":"stompSwitch","fxTarget":"stompSwitch","loopHold":"undo","fxHold":"","valid":true,"type":1,"channel":1,"number":55},
                {"board":"delay","target":"stopAll","fxTarget":"stompSwitch","loopHold":"","fxHold":"","valid":true,"type":1,"channel":1,"number":56}]})"));
            const auto entry = [&] (BoardSlot slot) { return mapping.getEntry (mapping.findBoardEntry (slot)); };
            expect (entry (BoardSlot::A).fxHold == Action::UndoLive);              // the loopmind-8 default: gone
            expect (entry (BoardSlot::A).loopHold == Action::UndoTrack1);
            expect (entry (BoardSlot::B).fxHold == Action::Undo);               // edited: kept
            expect (entry (BoardSlot::C).fxHold == Action::PagePreset4);        // edited (not C's own preset): kept
            expect (entry (BoardSlot::Stomp).loopHold == Action::PagePreset1);  // no hold: gains preset 1 in both modes
            expect (entry (BoardSlot::Stomp).fxHold == Action::PagePreset1);
            expect (entry (BoardSlot::Modulation).loopHold == Action::Undo);    // edited: kept
            expect (entry (BoardSlot::Modulation).fxHold == Action::PagePreset2);
            expect (entry (BoardSlot::Delay).loopHold == Action::Count);        // LOOPER remapped off the stompbox: no hold added
            expect (entry (BoardSlot::Delay).fxHold == Action::PagePreset3);
            expectEquals ((int) entry (BoardSlot::Stomp).binding.number, 54);

            // saved as loopmind-10, a hold the player removes stays removed
            mapping.setHold (mapping.findBoardEntry (BoardSlot::Stomp), Action::Count, BoardMode::Loop);
            const auto saved = mapping.toVar();
            expectEquals (saved.getProperty ("profile", {}).toString(), juce::String ("loopmind-13"));
            mapping.fromVar (saved);
            expect (entry (BoardSlot::Stomp).loopHold == Action::Count);
            expect (entry (BoardSlot::Stomp).fxHold == Action::PagePreset1);
            expect (entry (BoardSlot::A).fxHold == Action::UndoLive);
        }

        beginTest ("loopmind-9 -> 10: LOOPER HOLD BANK DOWN = redo, HOLD BANK UP = the scene switch; edited switches stay");
        {
            MidiMapping mapping;
            const auto entry = [&] (BoardSlot slot) { return mapping.getEntry (mapping.findBoardEntry (slot)); };
            const auto load = [&mapping] (const char* bankUp, const char* bankDown)
            {
                mapping.fromVar (juce::JSON::parse (juce::String (R"({"profile":"loopmind-9","entries":[)")
                    + R"({"board":"bankUp",)" + bankUp + R"(,"fxTarget":"stompSwitch","fxHold":"nextPreset","valid":true,"type":1,"channel":1,"number":60},)"
                    + R"({"board":"bankDown",)" + bankDown + R"(,"fxTarget":"stompSwitch","fxHold":"prevPreset","valid":true,"type":1,"channel":1,"number":61}]})"));
            };

            // still on the 5.0.0 defaults (page up with no hold, page down with the press-mode hold): the new holds
            load (R"("target":"pageSwitchesUp","loopHold":"")", R"("target":"pageSwitchesDown","loopHold":"togglePressMode")");
            expect (entry (BoardSlot::BankUp).target == Target::action (Action::PageSwitchesUp));
            expect (entry (BoardSlot::BankUp).loopHold == Action::ToggleSceneSwitch);
            expect (entry (BoardSlot::BankDown).target == Target::action (Action::PageSwitchesDown));
            expect (entry (BoardSlot::BankDown).loopHold == Action::Redo);
            expect (entry (BoardSlot::BankUp).fxHold == Action::Count);    // PEDALBOARD: untouched
            expect (entry (BoardSlot::BankDown).fxHold == Action::PrevPreset);
            expectEquals ((int) entry (BoardSlot::BankUp).binding.number, 60);  // learned CCs: kept
            expectEquals ((int) entry (BoardSlot::BankDown).binding.number, 61);

            // edited holds stay
            load (R"("target":"pageSwitchesUp","loopHold":"undo")", R"("target":"pageSwitchesDown","loopHold":"stopAll")");
            expect (entry (BoardSlot::BankUp).loopHold == Action::Undo);
            expect (entry (BoardSlot::BankDown).loopHold == Action::StopAll);
            // an edited tap keeps its (no) hold, and its press-mode hold
            load (R"("target":"stopAll","loopHold":"")", R"("target":"nextScene","loopHold":"togglePressMode")");
            expect (entry (BoardSlot::BankUp).target == Target::action (Action::StopAll));
            expect (entry (BoardSlot::BankUp).loopHold == Action::Count);
            expect (entry (BoardSlot::BankDown).loopHold == Action::TogglePressMode);

            // saved as loopmind-10: a hold the player removes or sets back stays as it is
            load (R"("target":"pageSwitchesUp","loopHold":"")", R"("target":"pageSwitchesDown","loopHold":"togglePressMode")");
            mapping.setHold (mapping.findBoardEntry (BoardSlot::BankUp), Action::Count, BoardMode::Loop);
            mapping.setHold (mapping.findBoardEntry (BoardSlot::BankDown), Action::TogglePressMode, BoardMode::Loop);
            const auto saved = mapping.toVar();
            expectEquals (saved.getProperty ("profile", {}).toString(), juce::String ("loopmind-13"));
            mapping.fromVar (saved);
            expect (entry (BoardSlot::BankUp).loopHold == Action::Count);
            expect (entry (BoardSlot::BankDown).loopHold == Action::TogglePressMode);

            // the built-in profile (nothing learned) has the new holds
            MidiMapping fresh;
            expect (fresh.factoryEntry (BoardSlot::BankUp).holdFor (BoardMode::Loop) == Action::ToggleSceneSwitch);
            expect (fresh.factoryEntry (BoardSlot::BankDown).holdFor (BoardMode::Loop) == Action::Redo);
            expect (fresh.factoryEntry (BoardSlot::BankDown).holdFor (BoardMode::Pedalboard) == Action::PrevPreset);
        }

        beginTest ("1.7.0 settings: LOOPER switches still on Drive 1 / Drive 2 / Delay / Reverb become scene switches, edited ones stay");
        {
            // LoopMind 1.2-1.7 wrote layout "logic" and every switch
            const auto saved = juce::JSON::parse (R"({"layout":"logic","looper":{"stomp":"drive1","modulation":"chorus","delay":"delay","reverb":"none"},)"
                R"("pedalboard":{"bankUp":"pedalGain","function1":"pedalWhammy","bankDown":"pedalDelayTime","stomp":"tremolo",)"
                R"("modulation":"chorus","delay":"delay","reverb":"reverb","a":"autoFunk","b":"phaser","c":"compressor","d":"drive1","tap":"drive1"}})");
            const auto table = BoardStomps::fromVar (saved);
            const auto looper = [&table] (BoardSlot slot) { return table[(size_t) BoardMode::Loop][(size_t) slot]; };
            expectEquals (looper (BoardSlot::Stomp), BoardStomps::sceneCode (0));           // was Drive 1: scene 1
            expectEquals (looper (BoardSlot::Modulation), (int) TrackSlot::Chorus);          // edited: kept
            expectEquals (looper (BoardSlot::Delay), BoardStomps::sceneCode (2));           // was Delay: scene 3
            expectEquals (looper (BoardSlot::Reverb), BoardStomps::kNone);                   // edited (nothing): kept
            for (const auto slot : BoardStomps::kPedalboardSlots)   // PEDALBOARD exactly as saved (D edited to Drive 1)
                expectEquals (table[(size_t) BoardMode::Pedalboard][(size_t) slot],
                              slot == BoardSlot::D ? (int) TrackSlot::Drive1 : BoardStomps::defaultFor (BoardMode::Pedalboard, slot));

            // written again it is the new layout: a LOOPER switch set to Drive 1 now stays Drive 1
            auto edited = table;
            edited[(size_t) BoardMode::Loop][(size_t) BoardSlot::Stomp] = TrackSlot::Drive1;
            const auto again = BoardStomps::toVar (edited);
            expectEquals (again.getProperty ("layout", {}).toString(), juce::String (BoardStomps::kLayoutId));
            expectEquals (again.getProperty ("looper", {}).getProperty ("stomp", {}).toString(), juce::String ("drive1"));
            expect (BoardStomps::fromVar (again) == edited);
            expectEquals (BoardStomps::fromId ("preset3"), BoardStomps::presetCode (2));
            expectEquals (BoardStomps::id (BoardStomps::presetCode (3)), juce::String ("preset4"));

            // through the settings file, as the app loads it
            const auto file = juce::File::createTempFile (".json");
            auto* settingsRoot = new juce::DynamicObject();
            settingsRoot->setProperty ("boardStomps", saved);
            expect (file.replaceWithText (juce::JSON::toString (juce::var (settingsRoot))));
            AppSettings restored;
            expect (restored.load (file));
            file.deleteFile();
            expect (restored.boardStomps == BoardStomps::appFromVar (saved));

            // a 1.7.0 mapping (profile loopmind-6; saved now as loopmind-10) loads unchanged: its STOMP entry is the switch's assignment
            MidiMapping mapping;
            mapping.bind (Target::action (Action::StompSwitch), { MidiBinding::Type::CC, 1, 60, TriggerMode::Press }, BoardSlot::Stomp);
            auto mappingVar = mapping.toVar();
            expectEquals (mappingVar.getProperty ("profile", {}).toString(), juce::String ("loopmind-13"));
            MidiMapping loaded;
            loaded.fromVar (mappingVar);
            const auto entry = loaded.getEntry (loaded.findBoardEntry (BoardSlot::Stomp));
            expect (entry.target == Target::action (Action::StompSwitch));
            expect (entry.fxTarget == Target::action (Action::StompSwitch));
        }

        root.deleteRecursively();
    }
};

//==============================================================================
/** The Pedalboard view's layout (PedalboardLayout) is the same in LOOPER and PEDALBOARD: the
    bottom strip is always reserved, so the switch tiles never move when the mode changes. */
class PedalboardLayoutTest : public juce::UnitTest
{
public:
    PedalboardLayoutTest() : juce::UnitTest ("PedalboardLayout", "UI") {}

    void runTest() override
    {
        beginTest ("thirteen tiles, the display, the pedal and the strip: inside the pane, apart, mode and rack independent");
        {
            for (const auto& [w, h] : { std::pair { 1440, 760 }, std::pair { 1000, 520 }, std::pair { 2560, 1100 },
                                       std::pair { 720, 420 }, std::pair { 480, 220 }, std::pair { 480, 400 }, std::pair { 600, 280 } })
            {
                const auto layout = PedalboardLayout::compute (w, h);
                const PedalboardLayout::Box pane { 0, 0, w, h };
                const auto inside = [&pane] (const PedalboardLayout::Box& b)
                {
                    return b.x >= pane.x && b.y >= pane.y && b.right() <= pane.right() && b.bottom() <= pane.bottom();
                };
                std::vector<PedalboardLayout::Box> tiles;
                for (int s = 0; s <= (int) BoardSlot::Tap; ++s)
                    tiles.push_back (layout.cells[(size_t) s]);
                for (size_t i = 0; i < tiles.size(); ++i)
                {
                    expect (! tiles[i].isEmpty() && inside (tiles[i]));
                    expect (! tiles[i].intersects (layout.strip) && ! tiles[i].intersects (layout.stripHeading));
                    expect (! tiles[i].intersects (layout.pedal) && ! tiles[i].intersects (layout.display));
                    for (size_t j = i + 1; j < tiles.size(); ++j)
                        expect (! tiles[i].intersects (tiles[j]));
                    expectEquals (tiles[i].w, tiles[0].w);   // every tile the same size
                    expectEquals (tiles[i].h, tiles[0].h);
                }
                for (int s = (int) BoardSlot::ExpressionPedal; s < kNumBoardSlots; ++s)
                    expect (layout.cells[(size_t) s].isEmpty());
                // the strip is reserved below the tiles at a usable height, empty or not
                expect (layout.strip.h >= 60 && layout.strip.y > layout.cells[(size_t) BoardSlot::Tap].bottom());
                expect (tiles[0].w >= 74 && tiles[0].h >= 36); // switch badge and action in the Studio stack
                expect (layout.pedal.h >= 70 && layout.wah.h >= 40);
                expect (inside (layout.strip) && inside (layout.pedal) && inside (layout.wah) && inside (layout.display));
                // the same pane always gives the same layout (no mode, no rack count goes in), and
                // the rack's item widths never reach outside the strip
                expect (PedalboardLayout::compute (w, h).cells == layout.cells);
                for (int count = 0; count <= 16; ++count)
                    expect (PedalboardLayout::stripItemWidth (layout, count) * count <= layout.strip.w);
            }
        }
    }
};

LooperPresetsTest looperPresetsTest;
PedalboardLayoutTest pedalboardLayoutTest;
} // namespace

namespace
{
using namespace lmtest;

/** LOOPER A-D from the FBV, as the app receives it: the four Windows ports of one board
    (MidiInputRouter: isBoard, the duplicate filter, Engine::pushMidi) and the engine set up
    from a settings file the way MainComponent does it. */
class LooperRecordFromSettingsTest : public juce::UnitTest
{
public:
    LooperRecordFromSettingsTest() : juce::UnitTest ("LooperRecordFromSettings", "MIDI") {}

    struct Board
    {
        Rig& rig;
        MidiDuplicateFilter duplicates { MidiDuplicateFilter::kDefaultWindowMs };
        double nowMs = 1000.0;

        /** One switch message as the FBV can deliver it: the same bytes on all four ports. */
        void send (int cc, int value)
        {
            static const char* const ports[] { "FBV Shortboard Mk II", "MIDIIN2 (FBV Shortboard Mk II)",
                                               "MIDIIN3 (FBV Shortboard Mk II)", "MIDIIN4 (FBV Shortboard Mk II)" };
            const uint8_t data[] { 0xb0, (uint8_t) cc, (uint8_t) value };   // CC on channel 1
            int port = 0;
            for (const auto* portName : ports)
            {
                // MidiInputRouter::handleIncomingMidiMessage: board ports skip the keyboard hub
                jassert (MidiDevices::isBoard (portName));
                if (duplicates.accept ("global-" + juce::String (++port), portName, data, 3, nowMs))
                    rig.engine->pushMidi (data, 3);
                nowMs += 0.2;
            }
            rig.block (16);
            nowMs += 16.0;
        }

        void press (int cc) { send (cc, 127); send (cc, 0); }
    };

    static AppSettings settingsFrom (const juce::String& json)
    {
        const auto file = juce::File::createTempFile (".json");
        file.replaceWithText (json);
        AppSettings settings;
        settings.load (file);
        file.deleteFile();
        return settings;
    }

    /** MainComponent's constructor, engine part. */
    static void apply (Engine& engine, const AppSettings& settings)
    {
        engine.setMaxClipSeconds (settings.maxClipSeconds);
        engine.mapping().fromVar (settings.midiMappings);
        engine.setBoardSwitches ({ settings.boardSwitchScenes, settings.boardTrackPage, settings.boardScenePage });
        engine.setBoardMode (settings.boardMode);
        engine.setPressMode (settings.pressMode);
        engine.setMuteTiming (settings.muteTiming);
        engine.setRecordHoldSeconds (settings.recordHoldSeconds);
        engine.setStompAssignments (settings.boardStomps);
        Command c;
        c.type = Command::Type::SetMode;
        c.i64 = (int) LoopMode::Free;
        engine.post (c);
    }

    void runTest() override
    {
        beginTest ("the four Windows ports of the FBV are one board, never a keyboard");
        for (const auto* portName : { "FBV Shortboard Mk II", "MIDIIN2 (FBV Shortboard Mk II)",
                                  "MIDIIN3 (FBV Shortboard Mk II)", "MIDIIN4 (FBV Shortboard Mk II)" })
        {
            expect (MidiDevices::isBoard (portName));
            expectEquals (MidiDevices::groupKey (portName), juce::String ("FBV Shortboard Mk II"));
        }
        expect (! MidiDevices::isBoard ("Focusrite USB MIDI") && ! MidiDevices::isBoard ("MIDIIN2 (Oxygen 49 MKV)"));

        beginTest ("LOOPER, A-D TRACKS (a settings file with no board keys): A records, closes, then mutes");
        {
            Rig rig (1000, 4);
            apply (*rig.engine, settingsFrom (R"({ "midiMappings": { "profile": "loopmind-1", "entries": [] } })"));
            expect (rig.engine->fbv().mode() == BoardMode::Loop);
            expect (! rig.engine->boardSwitches().scenes);
            Board board { rig };
            for (int i = 0; i < 4; ++i)
            {
                board.press (28 + i);   // A-D: track 1-4
                expect (rig.state (i, 0) == ClipState::Recording || rig.state (i, 0) == ClipState::ArmedRecord);
                rig.run (1200);
                expect (rig.state (i, 0) == ClipState::Recording);
                board.press (28 + i);
                rig.run (2000);
                expect (rig.state (i, 0) == ClipState::Playing);
                expect (! rig.engine->trackParams (i).mute.load());
                board.press (28 + i);   // press mode MUTE
                rig.run (50);
                expect (rig.engine->trackParams (i).mute.load());
            }
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("A-D start on TRACKS even when an older settings file saved SCENES; the middle row selects scenes and records nothing");
        {
            Rig rig (1000, 4);
            apply (*rig.engine, settingsFrom (R"({ "midiMappings": { "profile": "loopmind-6", "entries": [] },
                                                   "boardSwitchScenes": true, "boardMode": "looper", "pressMode": "mute" })"));
            expect (! rig.engine->boardSwitches().scenes);
            Board board { rig };
            board.press (28);   // A: records on TRACKS straight away
            rig.run (1200);
            expect (rig.state (0, 0) == ClipState::Recording);
            board.press (28);   // close it
            rig.run (1200);

            board.press (25);   // MODULATION: scene 2 is empty
            expect (! rig.engine->boardSwitches().scenes);
            rig.run (1200);
            expectEquals (rig.engine->transport().selectedScene.load(), 1);
            for (int t = 0; t < 4; ++t)
                expect (rig.state (t, 1) == ClipState::Empty);
            expectEquals (rig.callbackAllocations, 0LL);
        }
    }
};

LooperRecordFromSettingsTest looperRecordFromSettingsTest;

/** The preset page the four preset holds recall (model/PresetPage.h, shared by the app and the
    Pedalboard plugin): names per switch, the switch holding the current preset, the empty slots. */
class PresetPageSlotsTest : public juce::UnitTest
{
public:
    PresetPageSlotsTest() : juce::UnitTest ("PresetPageSlots", "MIDI") {}

    void runTest() override
    {
        const auto list = [] (int count)
        {
            std::vector<FxPreset> presets;
            for (int i = 0; i < count; ++i)
            {
                FxPreset preset;
                preset.name = "P" + juce::String (i + 1);
                presets.push_back (preset);
            }
            return presets;
        };

        beginTest ("pages of four: counts, the page of an index, the index of a switch");
        {
            expectEquals (PresetPage::pageCount (0), 1);
            expectEquals (PresetPage::pageCount (4), 1);
            expectEquals (PresetPage::pageCount (5), 2);
            expectEquals (PresetPage::pageOf (-1), -1);
            expectEquals (PresetPage::pageOf (3), 0);
            expectEquals (PresetPage::pageOf (4), 1);
            expectEquals (PresetPage::indexFor (6, 1, 1), 5);
            expectEquals (PresetPage::indexFor (6, 1, 2), -1);   // the page has fewer
            expectEquals (PresetPage::indexFor (6, 0, 4), -1);   // no fifth switch
            expectEquals (PresetPage::indexFor (6, -1, 0), -1);
        }

        beginTest ("the current preset's switch is marked, by name; an empty slot falls back to its number");
        {
            const auto presets = list (6);
            const auto s = PresetPage::slots (presets, 0, 2);
            expectEquals (s.page, 0);
            expectEquals (s.pages, 2);
            expectEquals (s.selected, 2);
            expect (! s.currentElsewhere());
            expectEquals (s.name[0], juce::String ("P1"));
            expectEquals (s.name[3], juce::String ("P4"));
            expectEquals (PresetPage::holdText (s, 0), juce::String ("H: P1"));
            expectEquals (PresetPage::holdText (s, 2), "H: " + PresetPage::marker() + "P3");
            expectEquals (PresetPage::holdText (s, 4), juce::String());

            const auto second = PresetPage::slots (presets, 1, 5);
            expectEquals (second.selected, 1);
            expectEquals (second.index[1], 5);
            expectEquals (second.index[2], -1);
            expect (second.name[2].isEmpty());
            expectEquals (PresetPage::holdText (second, 2), juce::String ("H: preset 3"));
            expectEquals (PresetPage::holdText (second, 3), juce::String ("H: preset 4"));
        }

        beginTest ("no switch is marked for a custom sound or a preset on another page; the page is clamped");
        {
            const auto presets = list (6);
            const auto custom = PresetPage::slots (presets, 0, -1);
            expectEquals (custom.selected, -1);
            expect (! custom.currentElsewhere());
            expectEquals (custom.currentPage(), -1);
            const auto elsewhere = PresetPage::slots (presets, 0, 4);
            expectEquals (elsewhere.selected, -1);
            expect (elsewhere.currentElsewhere());
            expectEquals (elsewhere.currentPage(), 1);
            for (int slot = 0; slot < PresetPage::kSize; ++slot)
                expect (! PresetPage::holdText (elsewhere, slot).contains (PresetPage::marker()));
            expectEquals (PresetPage::slots (presets, 9, -1).page, 1);
            expectEquals (PresetPage::slots (presets, 0, 99).current, -1);   // out of the list: none
            const auto empty = PresetPage::slots ({}, 0, -1);
            expectEquals (empty.pages, 1);
            expectEquals (PresetPage::holdText (empty, 0), juce::String ("H: preset 1"));
        }

        beginTest ("the plugin's page: the one its current preset is on, the first when there is none");
        {
            // PedalboardProcessor::presetPage(): std::max (0, pageOf (currentPreset))
            const auto presets = list (9);
            for (const auto [current, page, selected] : { std::tuple { -1, 0, -1 }, std::tuple { 0, 0, 0 }, std::tuple { 7, 1, 3 }, std::tuple { 8, 2, 0 } })
            {
                const auto s = PresetPage::slots (presets, std::max (0, PresetPage::pageOf (current)), current);
                expectEquals (s.page, page);
                expectEquals (s.selected, selected);
            }
        }
    }
};

PresetPageSlotsTest presetPageSlotsTest;
} // namespace
