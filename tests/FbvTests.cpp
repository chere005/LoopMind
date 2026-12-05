#include "TestRig.h"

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
            bindBoard (engine, BoardSlot::Reverb, 25);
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

        beginTest ("momentary press fires at the edge and its hold clears the original scene at 600 ms");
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

        beginTest ("mode switches preserve audio, trigger each mode's mappings, and fire overlay holds");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            bindBoard (engine, BoardSlot::A, 20);
            bindBoard (engine, BoardSlot::Function2, 22);
            ccAt (rig, 20, 127);
            ccAt (rig, 20, 0);
            ccAt (rig, 22, 127);
            expect (engine.fbv().mode() == BoardMode::Fx);
            expect (rig.state (0, 0) == ClipState::Recording);
            ccAt (rig, 20, 127);
            ccAt (rig, 20, 0);
            expectEquals ((int) engine.fbv().fxRequests(), 1);
            expect (rig.state (0, 0) == ClipState::Recording);
            rig.run (600);
            expectEquals ((int) engine.fbv().overlayRequests(), 1);
            ccAt (rig, 22, 0);
            ccAt (rig, 22, 127);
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

        beginTest ("mode-specific edits round trip and legacy FUNCTION 2 gains the new default");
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

            const auto legacy = juce::JSON::parse (R"([{"board":"function2","target":"redo","valid":true,"type":1,"channel":1,"number":22,"trigger":"press"}])");
            restored.fromVar (legacy);
            const auto entry = restored.getEntry (restored.findBoardEntry (BoardSlot::Function2));
            expect (entry.targetFor (BoardMode::Loop) == Target::action (Action::ToggleBoardMode));
            expect (entry.targetFor (BoardMode::Fx) == Target::action (Action::ToggleBoardMode));
            expect (entry.holdFor (BoardMode::Loop) == Action::ToggleBoardOverlay);
            expectEquals ((int) entry.binding.number, 22);
        }
    }
};

FbvPerformanceTest fbvPerformanceTest;
} // namespace
