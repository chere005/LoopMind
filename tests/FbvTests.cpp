#include "TestRig.h"
#include <set>
#include "midi/BoardKeys.h"
#include "midi/MidiDuplicateFilter.h"
#include "model/AppSettings.h"
#include "model/BoardController.h"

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
            engine.mapping().bind (Target::action (Action::ToggleMetronome), { MidiBinding::Type::CC, 1, 25, TriggerMode::Press },
                                   BoardSlot::Reverb);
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

        beginTest ("momentary press fires at the edge and its hold drops the unfinished take of the original scene at 600 ms");
        {
            Rig rig (1000, 4);
            rig.sizes = { 13, 101, 33 };
            auto& engine = *rig.engine;
            bindBoard (engine, BoardSlot::A, 20);
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);

            ccAt (rig, 20, 127, 13, 30);
            expect (rig.state (0, 0) == ClipState::Recording);
            expect (engine.fbv().pressed (BoardSlot::A));
            ccAt (rig, 20, 100); // another high value isn't another rising edge
            expect (rig.state (0, 0) == ClipState::Recording);
            expectEquals ((int) engine.fbv().presses (BoardSlot::A), 1);

            rig.post (Command::Type::Select, 1, 1);
            rig.run (613 - rig.clock - 1);
            expect (rig.state (0, 0) == ClipState::Recording);
            rig.block (1);
            expect (rig.state (0, 0) == ClipState::Empty);
            expectEquals (engine.transport().selectedScene.load(), 1);
            ccAt (rig, 20, 0);
            expect (! engine.fbv().pressed (BoardSlot::A));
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
            // the former FX layout is only reachable through a user mapping of ToggleBoardMode
            engine.mapping().bind (Target::action (Action::ToggleBoardMode), { MidiBinding::Type::CC, 1, 22, TriggerMode::Press },
                                   BoardSlot::Function2);
            ccAt (rig, 20, 127);
            ccAt (rig, 20, 0);
            ccAt (rig, 22, 127);
            expect (engine.fbv().mode() == BoardMode::Loop);   // FUNCTION 2 holds: its tap waits for the release
            ccAt (rig, 22, 0);
            expect (engine.fbv().mode() == BoardMode::Fx);
            expect (rig.state (0, 0) == ClipState::Recording);
            ccAt (rig, 20, 127);
            ccAt (rig, 20, 0);
            Engine::UiRequest recall;   // A in FX mode recalls preset 1 on the message thread
            expect (engine.popUiRequest (recall) && recall.action == Action::RecallPreset1);
            expect (rig.state (0, 0) == ClipState::Recording);
            ccAt (rig, 22, 127);
            rig.run (600);   // FX layout: the hold still shows the board
            expectEquals ((int) engine.fbv().overlayRequests(), 1);
            ccAt (rig, 22, 0);   // the hold fired: the release does not tap
            expect (engine.fbv().mode() == BoardMode::Fx);
            ccAt (rig, 22, 127);
            ccAt (rig, 22, 0);
            expect (engine.fbv().mode() == BoardMode::Loop);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("TAP hold captures the monitored input, mutes monitoring, and the next TAP exits");
        {
            Rig rig (1000, 4);
            rig.source = [] (int64_t, int channel) { return channel == 0 ? 0.15f : 0.37f; };
            auto& engine = *rig.engine;
            engine.trackParams (0).inputChannel.store (1);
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
            source.setTarget (index, Target::action (Action::ToggleDelay), BoardMode::Fx);
            source.setHold (index, Action::Count, BoardMode::Loop);
            source.setHold (index, Action::Undo, BoardMode::Fx);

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
            expect (function2.targetFor (BoardMode::Loop) == Target::action (Action::PlayStopAll));
            expect (function2.holdFor (BoardMode::Loop) == Action::ToggleSwitchMode);
            expectEquals ((int) function2.binding.number, 21);
            const auto generic = restored.findTargetEntry (Target::action (Action::StopAll));
            expect (generic >= 0 && restored.getEntry (generic).valid);
            expect (restored.toVar().getProperty ("profile", {}).toString() == "loopmind-3");

            // loopmind-2 settings: switches still on the former built-in FUNCTION / BANK actions
            // move to the current layout; an edited one is kept
            const auto before = juce::JSON::parse (R"({"profile":"loopmind-2","entries":[)"
                R"({"board":"function1","target":"undo","fxTarget":"cycle","loopHold":"redo","fxHold":"undo","valid":true,"type":1,"channel":1,"number":40,"trigger":"press"},)"
                R"({"board":"function2","target":"playStopAll","fxTarget":"toggleBoardMode","loopHold":"toggleBoardOverlay","fxHold":"toggleBoardOverlay","valid":true,"type":1,"channel":1,"number":41,"trigger":"press"},)"
                R"({"board":"bankUp","target":"nextPresetBank","fxTarget":"nextPresetBank","loopHold":"","fxHold":"","valid":true,"type":1,"channel":1,"number":42,"trigger":"press"},)"
                R"({"board":"bankDown","target":"stopAll","fxTarget":"prevPresetBank","loopHold":"","fxHold":"","valid":true,"type":1,"channel":1,"number":43,"trigger":"press"}]})");
            restored.fromVar (before);
            const auto entry = [&restored] (BoardSlot slot) { return restored.getEntry (restored.findBoardEntry (slot)); };
            expect (entry (BoardSlot::Function1).target == Target::action (Action::AddTrack));
            expect (entry (BoardSlot::Function1).holdFor (BoardMode::Loop) == Action::Undo);
            expect (entry (BoardSlot::Function2).target == Target::action (Action::PlayStopAll));
            expect (entry (BoardSlot::Function2).holdFor (BoardMode::Loop) == Action::ToggleSwitchMode);
            expect (entry (BoardSlot::BankUp).holdFor (BoardMode::Loop) == Action::PageSwitchesUp);
            expect (entry (BoardSlot::BankDown).target == Target::action (Action::StopAll));
            expect (entry (BoardSlot::BankDown).holdFor (BoardMode::Loop) == Action::Count);
        }

        beginTest ("duplicate ports: names of one device's ports reduce to the device");
        {
            expectEquals (MidiDuplicateFilter::deviceOf ("MIDIIN2 (FBV Shortboard Mk II)"), juce::String ("FBV Shortboard Mk II"));
            expectEquals (MidiDuplicateFilter::deviceOf ("MIDIIN4 (FBV Shortboard Mk II)"), juce::String ("FBV Shortboard Mk II"));
            expectEquals (MidiDuplicateFilter::deviceOf ("FBV Shortboard Mk II"), juce::String ("FBV Shortboard Mk II"));
            expectEquals (MidiDuplicateFilter::deviceOf ("FBV Shortboard Mk II Port 3"), juce::String ("FBV Shortboard Mk II"));
            expectEquals (MidiDuplicateFilter::deviceOf ("FBV Shortboard Mk II MIDI 1"), juce::String ("FBV Shortboard Mk II"));
            expectEquals (MidiDuplicateFilter::deviceOf ("Focusrite USB MIDI"), juce::String ("Focusrite USB MIDI"));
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
            expectEquals (kNumActions, 53);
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
                expectEquals (mapping.match (ch2, 3, hits, 4, BoardMode::Loop), 0);
            }
            // nothing of the profile is saved: it is built in
            const auto saved = mapping.toVar();
            expectEquals (saved.getProperty ("entries", {}).size(), 0);

            // the one-mode layout
            expect (defaultBoardTarget (BoardSlot::A, BoardMode::Loop) == Target::action (Action::CycleTrack1));
            expect (defaultBoardTarget (BoardSlot::D, BoardMode::Loop) == Target::action (Action::CycleTrack4));
            expect (defaultBoardHold (BoardSlot::A, BoardMode::Loop) == Action::UndoTrack1);
            expect (defaultBoardHold (BoardSlot::D, BoardMode::Loop) == Action::UndoTrack4);
            expect (defaultBoardTarget (BoardSlot::Stomp, BoardMode::Loop) == Target::action (Action::RecallPreset1));
            expect (defaultBoardTarget (BoardSlot::Reverb, BoardMode::Loop) == Target::action (Action::RecallPreset4));
            expect (defaultBoardTarget (BoardSlot::BankUp, BoardMode::Loop) == Target::action (Action::NextPresetBank));
            expect (defaultBoardTarget (BoardSlot::BankDown, BoardMode::Loop) == Target::action (Action::PrevPresetBank));
            expect (defaultBoardHold (BoardSlot::BankUp, BoardMode::Loop) == Action::PageSwitchesUp);
            expect (defaultBoardHold (BoardSlot::BankDown, BoardMode::Loop) == Action::PageSwitchesDown);
            expect (defaultBoardTarget (BoardSlot::Function1, BoardMode::Loop) == Target::action (Action::AddTrack));
            expect (defaultBoardHold (BoardSlot::Function1, BoardMode::Loop) == Action::Undo);
            expect (defaultBoardTarget (BoardSlot::Function2, BoardMode::Loop) == Target::action (Action::PlayStopAll));
            expect (defaultBoardHold (BoardSlot::Function2, BoardMode::Loop) == Action::ToggleSwitchMode);
            expect (tapWaitsForRelease (Action::ToggleSwitchMode) && tapWaitsForRelease (Action::Undo));
            expect (! tapWaitsForRelease (Action::UndoTrack1) && ! tapWaitsForRelease (Action::ShowTuner)
                    && ! tapWaitsForRelease (Action::Count));
            expect (defaultBoardTarget (BoardSlot::Tap, BoardMode::Loop) == Target::action (Action::TapDelay));   // TAP = delay time, never tempo
            expect (defaultBoardHold (BoardSlot::Tap, BoardMode::Loop) == Action::ShowTuner);
            expect (defaultBoardTarget (BoardSlot::ToeSwitch, BoardMode::Loop) == Target::action (Action::TogglePedalMode));
            expect (defaultBoardTarget (BoardSlot::ExpressionPedal, BoardMode::Loop) == Target::continuous (Continuous::LivePedal));
            expect (defaultBoardTarget (BoardSlot::ExpressionJack, BoardMode::Loop) == Target::continuous (Continuous::SelectedTrackVolume));
            for (int s = 0; s < kNumBoardSlots; ++s)
                expect (defaultBoardTarget ((BoardSlot) s, BoardMode::Loop) != Target::action (Action::ToggleBoardMode));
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

        beginTest ("A cycles record / play / overdub / play, and A-D choose the live track");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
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

        beginTest ("holding A undoes the last layer even though its press started an overdub, then clears");
        {
            Rig rig (1000, 4);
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

        beginTest ("a new live track inherits the previous live track's FX; a set-up track does not");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            ProjectInfo project;
            BoardController controller (engine, project, juce::File());
            juce::StringArray messages;
            controller.onStatus = [&messages] (const juce::String& m) { messages.add (m); };

            expect (controller.loadStartupSound());   // app open: track 1 has "Clean"
            expect (project.trackFx[0] == FxPresets::factory()[0].stack);
            expectEquals (controller.soundName (0, 0), juce::String ("Clean"));
            controller.update();

            press (rig, 25);   // MODULATION: preset 2 of bank 1 on the live track
            controller.update();
            expect (project.trackFx[0] == FxPresets::factory()[1].stack);
            expectEquals (controller.soundName (0, 0), juce::String ("Crunch"));
            expectEquals (controller.activeBankSlot(), 1);

            press (rig, 29);   // B: track 2 becomes live and records with the same sound
            expect (rig.state (1, 0) == ClipState::Recording);
            controller.update();
            expect (! fxStackIsDry (project.trackFx[1]));
            expect (project.trackFx[1] == project.trackFx[0]);
            expectEquals (controller.soundName (1, 0), juce::String ("Crunch"));
            expect (engine.getTrackChain (1) != nullptr);
            expect (messages.joinIntoString ("\n").contains ("keeps the sound of"));
            rig.block (1);

            // a track that already holds a finished (dry) loop keeps its own sound
            std::vector<float> loop (300, 0.25f);
            const float* channels[] { loop.data() };
            expect (engine.installClip (2, 0, channels, 1, (int64_t) loop.size()));
            rig.run (10);
            rig.post (Command::Type::Select, 2, 0);
            rig.block (1);
            controller.update();
            expect (isTrackChain (project.trackFx[2]) && fxStackIsDry (project.trackFx[2]));
            expectEquals (controller.soundName (2, 0), juce::String ("Dry"));
        }

        beginTest ("app open: B on a one-track project adds track 2, which records with track 1's sound");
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
            expectEquals (controller.liveTrack(), 0);
            expect (engine.trackParams (0).monitor.load());

            press (rig, 28);   // A: record, close, play
            rig.run (300);
            press (rig, 28);
            press (rig, 29);   // B
            expectEquals (engine.transport().numTracks.load(), 2);
            expect (rig.state (1, 0) == ClipState::Recording);
            expect (rig.state (0, 0) == ClipState::Playing);
            controller.update();
            expectEquals (controller.liveTrack(), 1);
            expect (project.trackFx[1] == FxPresets::factory()[0].stack);
            expectEquals (controller.soundName (1, 0), juce::String ("Clean"));
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("STOMP applies preset 1 to the live track only, without interrupting playback");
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

            rig.post (Command::Type::Select, 3, 0);   // track 4 becomes live without recording
            rig.block (1);
            controller.update();                       // inherits Clean
            press (rig, 26);                           // DELAY: preset 3 (Lead)
            const auto playedBefore = rig.slot (0, 0).gen.load();
            controller.update();
            expectEquals (controller.bank(), 0);
            expect (project.trackFx[3] == FxPresets::factory()[2].stack);
            expect (project.trackFx[0] == FxPresets::factory()[0].stack);   // track 1 untouched
            expect (fxStackIsDry (project.trackFx[1]) && fxStackIsDry (project.trackFx[2]));
            rig.run (200);
            expect (rig.state (0, 0) == ClipState::Playing);
            expectEquals ((int) rig.slot (0, 0).gen.load(), (int) playedBefore);   // the loop itself never changed

            press (rig, 24);   // STOMP: Clean
            controller.update();
            expectEquals (controller.bank(), 0);
            expect (project.trackFx[3] == FxPresets::factory()[0].stack);
            expectEquals (controller.activeBankSlot(), 0);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("FUNCTION 2 stops all and plays all on release; its hold switches A-D and stops nothing");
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

            press (rig, 21);
            rig.run (10);
            expect (rig.state (0, 0) == ClipState::Stopped && rig.state (1, 0) == ClipState::Stopped);
            expect (! engine.transport().running.load());

            press (rig, 21);
            rig.run (10);
            expect (rig.state (0, 0) == ClipState::Playing && rig.state (1, 0) == ClipState::Playing);

            ccAt (rig, 21, 127);
            rig.run (650);
            ccAt (rig, 21, 0);
            expect (engine.boardSwitches().scenes);
            expectEquals ((int) engine.fbv().overlayRequests(), 0);   // the board view is the screen's (B)
            rig.run (10);
            expect (rig.state (0, 0) == ClipState::Playing && rig.state (1, 0) == ClipState::Playing);
            ccAt (rig, 21, 127);
            rig.run (650);
            ccAt (rig, 21, 0);
            expect (! engine.boardSwitches().scenes);
            expect (rig.state (0, 0) == ClipState::Playing && rig.state (1, 0) == ClipState::Playing);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("FUNCTION 1: tap adds a live empty track with the live track's chain, records nothing; hold undoes");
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
            press (rig, 25);   // MODULATION: Crunch on track 1
            controller.update();
            press (rig, 28);   // A: a loop on track 1
            rig.run (300);
            press (rig, 28);
            expect (rig.state (0, 0) == ClipState::Playing);
            const auto layersBefore = rig.slot (0, 0).layerCount.load();

            ccAt (rig, 20, 127);
            expectEquals (engine.transport().numTracks.load(), 1);   // the tap waits for the release
            ccAt (rig, 20, 0);
            rig.block (1);
            expectEquals (engine.transport().numTracks.load(), 2);
            expectEquals (engine.transport().selectedTrack.load(), 1);   // the new track is live
            expect (rig.state (1, 0) == ClipState::Empty);               // nothing records
            expect (rig.state (0, 0) == ClipState::Playing);             // the transport is untouched
            expectEquals (rig.slot (0, 0).layerCount.load(), layersBefore);
            controller.update();
            expect (project.trackFx[1] == project.trackFx[0]);           // the same chain and settings
            expectEquals (controller.soundName (1, 0), juce::String ("Crunch"));
            expect (engine.trackParams (1).monitor.load());
            expect (messages.joinIntoString ("\n").contains ("added and live"));

            // HOLD FUNCTION 1: undo the live track's last layer (and no track is added)
            press (rig, 28);   // A: track 1 live again, overdub a whole layer, keep it
            rig.run (500);
            press (rig, 28);
            expectEquals (rig.slot (0, 0).layerCount.load(), 2);
            ccAt (rig, 20, 127);
            rig.run (650);
            ccAt (rig, 20, 0);
            rig.run (10);
            expectEquals (rig.slot (0, 0).layerCount.load(), 1);
            expectEquals (engine.transport().numTracks.load(), 2);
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

        beginTest ("SCENES: A-D launch scenes at the playing scene's loop end; an empty scene is selected; holds do nothing");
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

            ccAt (rig, 21, 127);   // HOLD FUNCTION 2: A-D = SCENES
            rig.run (650);
            ccAt (rig, 21, 0);
            expect (engine.boardSwitches().scenes);
            rig.run (100);

            const auto lengthOne = engine.transport().sceneLength[0].load();
            expect (lengthOne >= 400 && lengthOne < 420);
            ccAt (rig, 29, 127);   // B: scene 2, queued for scene 1's loop end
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
            rig.run (700);   // a hold in SCENES does nothing: no undo, no clear
            ccAt (rig, 29, 0);
            expect (rig.state (1, 1) == ClipState::Playing);
            expect (rig.state (0, 0) != ClipState::Empty);

            press (rig, 30);   // C: scene 3 is empty: it becomes the selected scene, nothing starts
            expectEquals (engine.transport().selectedScene.load(), 2);
            expect (rig.state (0, 2) == ClipState::Empty && rig.state (1, 2) == ClipState::Empty);

            ccAt (rig, 21, 127);   // back to TRACKS: A records scene 3's own first loop
            rig.run (650);
            ccAt (rig, 21, 0);
            press (rig, 28);
            expect (rig.state (0, 2) == ClipState::Recording);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("HOLD BANK pages A-D by four and clamps; A then acts on track 5; tap BANK still steps the FX bank");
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
            hold (22);   // HOLD BANK UP: tracks 5-8 (4 tracks: 5-8 are the empty switches that add one)
            expectEquals (page(), 1);
            expectEquals (engine.transport().boardBank.load(), 0);   // the FX bank did not move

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

            hold (22);         // 5 tracks: 9-12 is not reachable yet, the page stays
            expectEquals (page(), 1);
            hold (23);
            hold (23);         // clamps at 1-4
            expectEquals (page(), 0);
            press (rig, 22);   // tap BANK UP: the FX bank, A-D stay
            expectEquals (engine.transport().boardBank.load(), 1);
            expectEquals (page(), 0);

            hold (21);         // SCENES: 8 scenes = two pages
            hold (22);
            hold (22);
            expectEquals (page(), 1);
            expectEquals (engine.boardSwitches().scenePage, 1);
            expectEquals (engine.boardSwitches().trackPage, 0);   // each mode keeps its own page
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("A-D mode and page persist in the app settings");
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
            expect (restored.boardSwitchScenes);
            expectEquals (restored.boardTrackPage, 2);
            expectEquals (restored.boardScenePage, 1);

            Rig rig (1000, 4, 0, 9);
            rig.engine->setBoardSwitches ({ restored.boardSwitchScenes, restored.boardTrackPage, restored.boardScenePage });
            expect (rig.engine->boardSwitches() == switches);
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
            controller.loadStartupSound();   // Clean: no wah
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
                for (const auto& slot : ProjectIO::liveTrackFx (engine, project, 0, 0))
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
            expect (isTrackChain (project.trackFx[0]));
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

BoardKeysTest boardKeysTest;
} // namespace
