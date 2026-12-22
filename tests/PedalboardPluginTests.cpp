// LoopMind Pedalboard (plugins/pedalboard/src): switch assignments by effect id, presets in the
// app's format, the live-instance registry and the allocation-free audio path.

#include "AllocGuard.h"
#include "PedalboardCore.h"
#include "PedalboardFbvPort.h"
#include "PedalboardLive.h"
#include "PedalboardState.h"
#include "VirtualMidiPort.h"
#include "model/FxPresetData.h"

#include <juce_events/juce_events.h>

#include <atomic>
#include <cmath>
#include <numbers>
#include <thread>

namespace
{
using namespace lm;

constexpr auto kCategory = "LoopMind";

struct Cc { uint8_t bytes[3]; };

Cc cc (int number, int value, int channel = 1)
{
    return { { (uint8_t) (0xb0 | (channel - 1)), (uint8_t) number, (uint8_t) value } };
}

/** What the FBV sends for a footswitch: CC on at press, off at release (the LoopMind profile). */
void tap (PedalboardCore& core, BoardSlot slot)
{
    const auto number = FbvLoopMindProfile::ccFor (slot);
    const auto down = cc (number, 127), up = cc (number, 0);
    core.handleMidi (down.bytes, 3);
    core.handleMidi (up.bytes, 3);
}

void pedalTo (PedalboardCore& core, int pedalCc, int value)
{
    const auto m = cc (pedalCc, value);
    core.handleMidi (m.bytes, 3);
}

/** Runs `blocks` blocks of a quiet guitar-ish sine through the core; returns the last block's peak. */
float run (PedalboardCore& core, int blocks, std::vector<float>& left, std::vector<float>& right, double& phase)
{
    float peak = 0.0f;
    for (int b = 0; b < blocks; ++b)
    {
        for (size_t i = 0; i < left.size(); ++i)
        {
            left[i] = right[i] = 0.1f * (float) std::sin (phase);
            phase += 2.0 * std::numbers::pi * 220.0 / 48000.0;
        }
        float* channels[] = { left.data(), right.data() };
        core.process (channels, 2, (int) left.size());
        peak = 0.0f;
        for (const auto v : left)
            peak = std::max (peak, std::abs (v));
    }
    return peak;
}

juce::File tempFolder (const juce::String& name)
{
    auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("loopmind-pedalboard-" + name);
    folder.deleteRecursively();
    folder.createDirectory();
    return folder;
}

//==============================================================================
class PedalboardMappingTest : public juce::UnitTest
{
public:
    PedalboardMappingTest() : juce::UnitTest ("PedalboardMapping", kCategory) {}

    void runTest() override
    {
        const auto table = BoardStomps::defaults();
        const auto expectResolves = [this] (const PedalboardChain& chain, const BoardStomps::Table& t)
        {
            // every switch sits on the effect its assignment names, wherever that effect is now
            for (const auto slot : BoardStomps::kPedalboardSlots)
            {
                const auto code = effectCodeOf (t[(size_t) BoardMode::Pedalboard][(size_t) slot]);
                const auto index = resolveAssignment (chain, t, slot);
                if (code == BoardStomps::kNone || ! chain.hasCode (code))
                    expectEquals (index, -1);
                else
                    expectEquals (chain.codes[(size_t) index], code);
            }
        };

        beginTest ("the standard chain resolves every default switch");
        {
            const auto chain = PedalboardChain::standard();
            expect (chain.isStandard());
            expectEquals (chain.size(), kTrackChainSize);
            expectResolves (chain, table);
            expectEquals (resolveAssignment (chain, table, BoardSlot::Tap), (int) TrackSlot::Drive1);
            expectEquals (resolveAssignment (chain, table, BoardSlot::Delay), (int) TrackSlot::Delay);
            // a pedal target is the effect it plays: GAIN = Drive 1, WHAMMY = the Whammy
            expectEquals (resolveAssignment (chain, table, BoardSlot::BankUp), (int) TrackSlot::Drive1);
            expectEquals (resolveAssignment (chain, table, BoardSlot::Function1), (int) TrackSlot::Whammy);
        }

        beginTest ("a reorder keeps every switch on the same effect");
        {
            auto chain = PedalboardChain::standard();
            const auto before = chain.stack;
            expect (chain.move (TrackSlot::Delay, 0));
            expect (chain.move (TrackSlot::Reverb, 3));
            expect (chain.move (TrackSlot::Drive1, TrackSlot::Reverb));
            expect (! chain.isStandard());
            expectResolves (chain, table);
            expect (chain.stack[0].type == FxType::Delay);   // the slots moved with their ids
            expectEquals (chain.codes[0], (int) TrackSlot::Delay);
            expectEquals (resolveAssignment (chain, table, BoardSlot::Delay), 0);

            // the two Drives swapped: A switch on Drive 1 stays on Drive 1 (not "the first Drive")
            auto drives = PedalboardChain::standard();
            expect (drives.move (TrackSlot::Drive2, TrackSlot::Drive1));
            expectEquals (drives.codes[(size_t) TrackSlot::Drive1], (int) TrackSlot::Drive2);
            expectEquals (resolveAssignment (drives, table, BoardSlot::Tap), (int) TrackSlot::Drive2);   // Drive 1 is second now
            expectEquals (resolveAssignment (drives, table, BoardSlot::D), (int) TrackSlot::Drive1);     // Drive 2 is first now
            expect (! (before == chain.stack));
        }

        beginTest ("remove and insert: the switch follows its effect, a removed one points nowhere");
        {
            auto chain = PedalboardChain::standard();
            const auto drive1 = chain.stack[(size_t) TrackSlot::Drive1];
            expect (chain.remove (TrackSlot::Drive1));
            expectEquals (chain.size(), kTrackChainSize - 1);
            expectEquals (resolveAssignment (chain, table, BoardSlot::Tap), -1);   // Drive 1 is gone
            expectEquals (resolveAssignment (chain, table, BoardSlot::D), (int) TrackSlot::Drive2 - 1);   // Drive 2 moved up one
            expectResolves (chain, table);
            const auto code = chain.insert (2, drive1);   // back in, anywhere
            expectEquals (code, (int) TrackSlot::Drive1);
            expectEquals (resolveAssignment (chain, table, BoardSlot::Tap), 2);
            expectResolves (chain, table);
            expectEquals (chain.insert (0, defaultFxSlot (FxType::Gain)), -1);   // no id for a type the chain has no slot of
            auto full = PedalboardChain::standard();
            expectEquals (full.insert (0, defaultFxSlot (FxType::Drive)), -1);   // both Drive ids are in use
        }

        beginTest ("re-assigning a switch is by id and survives a reorder");
        {
            auto t = table;
            t[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::A] = (int) TrackSlot::Reverb;
            auto chain = PedalboardChain::standard();
            chain.move (TrackSlot::Reverb, 0);
            expectEquals (resolveAssignment (chain, t, BoardSlot::A), 0);
            chain.move (0, 9);
            expectEquals (resolveAssignment (chain, t, BoardSlot::A), 9);
            t[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::A] = BoardStomps::kNone;
            expectEquals (resolveAssignment (chain, t, BoardSlot::A), -1);
            // saved by id, never by position
            t[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::A] = (int) TrackSlot::Reverb;
            const auto saved = BoardStomps::toVar (t);
            expectEquals (saved.getProperty ("pedalboard", {}).getProperty ("a", {}).toString(), juce::String ("reverb"));
        }

        beginTest ("the live switches act on the same effect after the chain was reordered and reinstalled");
        {
            PedalboardCore core;
            core.prepare (48000.0, 256);
            auto chain = PedalboardChain::standard();
            chain.move (TrackSlot::Delay, 0);
            chain.move (TrackSlot::Phaser, 15);
            core.install (chain);
            std::vector<float> l (256), r (256);
            double phase = 0.0;
            run (core, 2, l, r, phase);
            expectEquals (core.effectState (TrackSlot::Delay), 0);
            expectEquals (core.effectState (TrackSlot::Phaser), 0);
            tap (core, BoardSlot::Delay);   // DELAY switch
            tap (core, BoardSlot::B);       // B = Phaser
            run (core, 1, l, r, phase);
            expectEquals (core.effectState (TrackSlot::Delay), 1);
            expectEquals (core.effectState (TrackSlot::Phaser), 1);
            expectEquals (core.effectState (TrackSlot::Reverb), 0);
            expectEquals (core.stompState (BoardSlot::Delay), 1);
            expectEquals (core.stompState (BoardSlot::Reverb), 0);
            const auto live = core.currentChain();
            expectEquals (live.codes[0], (int) TrackSlot::Delay);   // the order and ids stay
            expect (! live.stack[0].bypassed);
            tap (core, BoardSlot::Delay);
            run (core, 1, l, r, phase);
            expectEquals (core.effectState (TrackSlot::Delay), 0);
        }

        // 600 ms at 48 kHz = 28800 samples: 112 blocks of 256 are just short of it, 113 reach it
        constexpr int kBlocksBeforeHold = 112;

        beginTest ("HOLD STOMP recalls preset 1 of the page at 600 ms, while held, without switching STOMP's effect");
        {
            PedalboardCore core;
            core.prepare (48000.0, 256);
            core.install (PedalboardChain::standard());
            std::vector<float> l (256), r (256);
            double phase = 0.0;
            run (core, 2, l, r, phase);
            const auto before = core.stompState (BoardSlot::Stomp);
            const auto down = cc (FbvLoopMindProfile::ccFor (BoardSlot::Stomp), 127);
            const auto up = cc (FbvLoopMindProfile::ccFor (BoardSlot::Stomp), 0);
            core.handleMidi (down.bytes, 3);
            run (core, kBlocksBeforeHold, l, r, phase);
            expectEquals (core.takePresetRequest().slot, -1);        // not yet
            expectEquals (core.stompState (BoardSlot::Stomp), before);   // the press alone switches nothing
            run (core, 1, l, r, phase);
            const auto request = core.takePresetRequest();
            expectEquals (request.slot, 0);                          // fired while the switch is still down
            expectEquals (request.step, 0);
            core.handleMidi (up.bytes, 3);                           // the release after a fired hold does nothing
            run (core, 1, l, r, phase);
            expectEquals (core.stompState (BoardSlot::Stomp), before);
            expectEquals (core.takePresetRequest().slot, -1);
        }

        beginTest ("a short tap of STOMP switches its effect on the release, and recalls nothing");
        {
            PedalboardCore core;
            core.prepare (48000.0, 256);
            core.install (PedalboardChain::standard());
            std::vector<float> l (256), r (256);
            double phase = 0.0;
            run (core, 2, l, r, phase);
            const auto before = core.stompState (BoardSlot::Stomp);
            const auto down = cc (FbvLoopMindProfile::ccFor (BoardSlot::Stomp), 127);
            const auto up = cc (FbvLoopMindProfile::ccFor (BoardSlot::Stomp), 0);
            core.handleMidi (down.bytes, 3);
            run (core, 10, l, r, phase);
            expectEquals (core.stompState (BoardSlot::Stomp), before);       // waits for the release
            core.handleMidi (up.bytes, 3);
            run (core, 1, l, r, phase);
            expectEquals (core.stompState (BoardSlot::Stomp), 1 - before);
            run (core, kBlocksBeforeHold + 2, l, r, phase);          // released: no late hold
            expectEquals (core.takePresetRequest().slot, -1);
            // a click on the tile stays an immediate switch
            core.pressSlot (BoardSlot::Stomp);
            run (core, 1, l, r, phase);
            expectEquals (core.stompState (BoardSlot::Stomp), before);
            expectEquals (core.takePresetRequest().slot, -1);
        }

        beginTest ("HOLD MODULATION, DELAY, REVERB recall presets 2, 3, 4 of the page; HOLD BANK UP steps at 600 ms");
        {
            PedalboardCore core;
            core.prepare (48000.0, 256);
            core.install (PedalboardChain::standard());
            std::vector<float> l (256), r (256);
            double phase = 0.0;
            run (core, 2, l, r, phase);
            const BoardSlot slots[] = { BoardSlot::Modulation, BoardSlot::Delay, BoardSlot::Reverb };
            for (int i = 0; i < 3; ++i)
            {
                const auto before = core.stompState (slots[i]);
                const auto down = cc (FbvLoopMindProfile::ccFor (slots[i]), 127);
                const auto up = cc (FbvLoopMindProfile::ccFor (slots[i]), 0);
                core.handleMidi (down.bytes, 3);
                run (core, kBlocksBeforeHold + 1, l, r, phase);
                expectEquals (core.takePresetRequest().slot, i + 1);
                core.handleMidi (up.bytes, 3);
                run (core, 1, l, r, phase);
                expectEquals (core.stompState (slots[i]), before);
            }
            const auto bankDown = cc (FbvLoopMindProfile::ccFor (BoardSlot::BankUp), 127);
            const auto bankUp = cc (FbvLoopMindProfile::ccFor (BoardSlot::BankUp), 0);
            core.handleMidi (bankDown.bytes, 3);
            run (core, kBlocksBeforeHold + 1, l, r, phase);
            expectEquals (core.takePresetRequest().step, 1);   // while held
            core.handleMidi (bankUp.bytes, 3);
            run (core, 1, l, r, phase);
            const auto after = core.takePresetRequest();
            expectEquals (after.step, 0);
            expectEquals (after.slot, -1);
            expect (core.pedalAim() == PedalAim::Wah);         // BANK UP's GAIN was not aimed
        }

        beginTest ("A-D switch on the press (momentary) and have no hold");
        {
            PedalboardCore core;
            core.prepare (48000.0, 256);
            core.install (PedalboardChain::standard());
            std::vector<float> l (256), r (256);
            double phase = 0.0;
            run (core, 2, l, r, phase);
            for (const auto slot : { BoardSlot::A, BoardSlot::B, BoardSlot::C, BoardSlot::D })
            {
                const auto before = core.stompState (slot);
                const auto down = cc (FbvLoopMindProfile::ccFor (slot), 127);
                const auto up = cc (FbvLoopMindProfile::ccFor (slot), 0);
                core.handleMidi (down.bytes, 3);
                run (core, 1, l, r, phase);
                expectEquals (core.stompState (slot), 1 - before);     // on the press
                run (core, kBlocksBeforeHold + 2, l, r, phase);
                expectEquals (core.takePresetRequest().slot, -1);      // held past 600 ms: no preset
                core.handleMidi (up.bytes, 3);
                run (core, 1, l, r, phase);
                expectEquals (core.stompState (slot), 1 - before);     // the release changes nothing
            }
        }

        beginTest ("a latching (toggle) mapping: STOMP switches on the press and has no hold");
        {
            PedalboardCore core;
            core.prepare (48000.0, 256);
            core.install (PedalboardChain::standard());
            MidiMapping mapping;
            MappingEntry entry;
            entry.used = true;
            entry.valid = true;
            entry.binding = { MidiBinding::Type::CC, 3, 77, TriggerMode::AnyChange };
            entry.boardSlot = BoardSlot::Stomp;
            entry.target = defaultBoardTarget (BoardSlot::Stomp, BoardMode::Loop);
            entry.fxTarget = defaultBoardTarget (BoardSlot::Stomp, BoardMode::Pedalboard);
            entry.fxHold = defaultBoardHold (BoardSlot::Stomp, BoardMode::Pedalboard);
            mapping.setEntry (0, entry);
            core.setMapping (mapping.toVar());
            std::vector<float> l (256), r (256);
            double phase = 0.0;
            run (core, 2, l, r, phase);
            expectEquals (core.stompState (BoardSlot::Stomp), 0);
            const auto on = cc (77, 127, 3);
            core.handleMidi (on.bytes, 3);
            run (core, 1, l, r, phase);
            expectEquals (core.stompState (BoardSlot::Stomp), 1);   // on the press
            run (core, kBlocksBeforeHold + 2, l, r, phase);
            expectEquals (core.takePresetRequest().slot, -1);   // no hold on a latching switch
            const auto off = cc (77, 0, 3);
            core.handleMidi (off.bytes, 3);
            run (core, 1, l, r, phase);
            expectEquals (core.stompState (BoardSlot::Stomp), 0);
        }
    }
};

static PedalboardMappingTest pedalboardMappingTest;

//==============================================================================
class PedalboardPresetsTest : public juce::UnitTest
{
public:
    PedalboardPresetsTest() : juce::UnitTest ("PedalboardPresets", kCategory) {}

    static juce::String text (const juce::var& v) { return juce::JSON::toString (v, false); }
    static juce::String compact (const juce::var& v) { return juce::JSON::toString (v, juce::JSON::FormatOptions{}.withSpacing (juce::JSON::Spacing::none)); }

    void runTest() override
    {
        const auto folder = tempFolder ("presets");

        beginTest ("a preset saved by the app's code loads in the plugin and exports back identical");
        {
            auto custom = BoardStomps::defaults();
            custom[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::A] = (int) TrackSlot::Reverb;
            custom[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::Tap] = BoardStomps::pedalCode (PedalAim::DelayTime);
            custom[(size_t) BoardMode::Loop][(size_t) BoardSlot::Stomp] = BoardStomps::presetCode (2);
            auto stack = FxPresets::factory()[2].stack;   // Lead
            stack[(size_t) TrackSlot::Delay].values[DelayParam::Time] = 333.0f;
            juce::String error;
            juce::File written;
            expect (FxPresets::saveUser (folder, "Round Trip", stack, error, &written, {}, BoardStomps::toVar (custom)), error);

            const auto original = juce::JSON::parse (written);
            const auto loaded = FxPresets::loadUser (folder);
            expectEquals ((int) loaded.size(), 1);
            PedalboardState state;
            state.applyPreset (loaded[0]);
            expectEquals (state.name, juce::String ("Round Trip"));
            expect (state.chain.isStandard());
            expect (state.chain.stack == stack);
            expectEquals (state.stompFor (BoardSlot::A), (int) TrackSlot::Reverb);
            expectEquals (state.stompFor (BoardSlot::Tap), BoardStomps::pedalCode (PedalAim::DelayTime));
            expectEquals (state.table[(size_t) BoardMode::Loop][(size_t) BoardSlot::Stomp], BoardStomps::presetCode (2));
            // the plugin's export is the app's JSON, field for field
            expectEquals (text (state.toPresetVar()), text (original));
            expectEquals (text (state.toPresetVar().getProperty ("fx", {})), text (original.getProperty ("fx", {})));
            expectEquals (text (state.toPresetVar().getProperty ("board", {})), text (original.getProperty ("board", {})));
        }

        beginTest ("plugin state round trip: state text -> state -> the same app preset");
        {
            PedalboardState state;
            state.applyPreset (FxPresets::factory()[1]);   // Crunch
            state.assign (BoardSlot::C, BoardStomps::pedalCode (PedalAim::Gain));
            state.namFile = "/Users/someone/Models/Amp.nam";
            state.listenDirect = ! PedalboardState::defaultListenDirect();
            state.inputGainDb = 3.5f;
            state.outputGainDb = -2.0f;
            const auto textState = state.toStateText();
            PedalboardState back;
            expect (back.fromStateText (textState));
            expectEquals (text (back.toPresetVar()), text (state.toPresetVar()));
            expectEquals (back.namFile, state.namFile);
            expect (back.listenDirect == state.listenDirect);
            expectWithinAbsoluteError (back.inputGainDb, 3.5f, 1.0e-4f);
            expectWithinAbsoluteError (back.outputGainDb, -2.0f, 1.0e-4f);
            expectEquals (back.stompFor (BoardSlot::C), BoardStomps::pedalCode (PedalAim::Gain));
            expectEquals (textState, back.toStateText());

            // the app reads the plugin's state as one of its own presets
            const auto app = FxPresets::fromJson (state.toStateVar());
            expect (app.has_value());
            if (app)
            {
                expect (app->stack == state.chain.stack);
                expectEquals (app->name, state.name);
                expectEquals (text (app->board), text (BoardStomps::toVar (state.table)));
            }
        }

        beginTest ("export writes the app's preset folder format; a preset without a board leaves the switches");
        {
            PedalboardState state;
            state.applyPreset (FxPresets::factory()[3]);
            state.assign (BoardSlot::D, (int) TrackSlot::Room);
            juce::String error;
            juce::File written;
            expect (FxPresets::saveUser (folder, "From Plugin", state.chain.stack, error, &written, state.plugins,
                                         BoardStomps::toVar (state.table)), error);
            bool found = false;
            for (const auto& preset : FxPresets::loadUser (folder))
                if (preset.name == "From Plugin")
                {
                    found = true;
                    expect (preset.stack == state.chain.stack);
                    expect (preset.board.isObject());
                    expectEquals (BoardStomps::fromVar (preset.board)[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::D], (int) TrackSlot::Room);
                }
            expect (found, "the app lists the exported preset");

            PedalboardState keep;
            keep.assign (BoardSlot::B, (int) TrackSlot::Eq1);
            keep.applyPreset (FxPresets::factory()[0]);   // factory presets carry no board
            expectEquals (keep.stompFor (BoardSlot::B), (int) TrackSlot::Eq1);
        }

        beginTest ("a 3.5.0 board table (scenes on LOOPER's quick switches) round-trips through the plugin; ids from a later version are kept");
        {
            // the board table LoopMind 3.5.0 saved (BoardStomps::toVar, layout "logic-scenes"): the four scenes moved
            // around the quick switches and PEDALBOARD A edited. Pedalboard 1.3.0 did not know "scene1-4" and wrote
            // them back as "none"
            const juce::String board350 =
                R"({"layout":"logic-scenes","looper":{"stomp":"scene3","modulation":"scene1","delay":"scene4","reverb":"scene2"},)"
                R"("pedalboard":{"bankUp":"pedalGain","bankDown":"pedalDelayTime","function1":"pedalWhammy","stomp":"tremolo",)"
                R"("modulation":"chorus","delay":"delay","reverb":"reverb","a":"reverb","b":"phaser","c":"compressor","d":"drive2","tap":"drive1"}})";
            const auto preset350 = FxPresets::toJson ("Scenes 3.5.0", FxPresets::factory()[1].stack, {}, juce::JSON::parse (board350));

            PedalboardState state;
            expect (state.fromVar (preset350));
            const auto loop = [&state] (BoardSlot slot) { return state.table[(size_t) BoardMode::Loop][(size_t) slot]; };
            expectEquals (loop (BoardSlot::Stomp), BoardStomps::sceneCode (2));
            expectEquals (loop (BoardSlot::Modulation), BoardStomps::sceneCode (0));
            expectEquals (loop (BoardSlot::Delay), BoardStomps::sceneCode (3));
            expectEquals (loop (BoardSlot::Reverb), BoardStomps::sceneCode (1));
            expectEquals (state.stompFor (BoardSlot::A), (int) TrackSlot::Reverb);
            // serialized again (export, host state), it is the table as read, byte for byte
            expectEquals (compact (state.toPresetVar().getProperty ("board", {})), board350);
            PedalboardState back;
            expect (back.fromStateText (state.toStateText()));
            expectEquals (compact (back.toPresetVar().getProperty ("board", {})), board350);
            expect (back.table == state.table);
            // the current format round-trips losslessly too
            expectEquals (compact (BoardStomps::toVar (BoardStomps::fromVar (juce::JSON::parse (board350)))), board350);
            for (int code = BoardStomps::kNone; code < BoardStomps::kCount; ++code)
            {
                auto table = BoardStomps::defaults();
                table[(size_t) BoardMode::Loop][(size_t) BoardSlot::Delay] = code;
                table[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::C] = code;
                const auto once = compact (BoardStomps::toVar (table));
                expect (BoardStomps::fromVar (juce::JSON::parse (once)) == table, BoardStomps::id (code));
                expectEquals (compact (BoardStomps::toVar (BoardStomps::fromVar (juce::JSON::parse (once)))), once);
            }

            // The same loss one version on: a table from a later LoopMind, with a layout, ids, a switch and a
            // section this version does not know. Read and written again, all of it is still there; a switch
            // edited here takes the new value
            const juce::String later =
                R"({"layout":"logic-scenes-2","looper":{"stomp":"scene7","modulation":"scene1","delay":"delay","reverb":"sceneNext","a":"scene5"},)"
                R"("pedalboard":{"bankUp":"pedalGain","bankDown":"pedalDelayTime","function1":"pedalWhammy","stomp":"tremolo",)"
                R"("modulation":"chorus","delay":"delay","reverb":"looperRecord","a":"autoFunk","b":"phaser","c":"compressor","d":"drive2","tap":"drive1"},)"
                R"("fcb":{"switch1":"scene6"}})";
            PedalboardState newer;
            expect (newer.fromVar (FxPresets::toJson ("Later", FxPresets::factory()[1].stack, {}, juce::JSON::parse (later))));
            expectEquals (newer.table[(size_t) BoardMode::Loop][(size_t) BoardSlot::Modulation], BoardStomps::sceneCode (0));
            expectEquals (newer.table[(size_t) BoardMode::Loop][(size_t) BoardSlot::Delay], (int) TrackSlot::Delay);   // no 1.7.0 migration
            expectEquals (compact (newer.toPresetVar().getProperty ("board", {})), later);
            PedalboardState newerBack;
            expect (newerBack.fromStateText (newer.toStateText()));
            expectEquals (compact (newerBack.toPresetVar().getProperty ("board", {})), later);
            newerBack.assign (BoardSlot::Reverb, (int) TrackSlot::Room);
            const auto edited = newerBack.toPresetVar().getProperty ("board", {});
            expectEquals (edited.getProperty ("pedalboard", {}).getProperty ("reverb", {}).toString(), juce::String ("room"));
            expectEquals (edited.getProperty ("looper", {}).getProperty ("stomp", {}).toString(), juce::String ("scene7"));
            expectEquals (edited.getProperty ("looper", {}).getProperty ("a", {}).toString(), juce::String ("scene5"));
            expectEquals (compact (edited.getProperty ("fcb", {})), juce::String (R"({"switch1":"scene6"})"));
        }

        beginTest ("FBV listening default by host and OS, and the status line says what happened");
        {
            using S = PedalboardState;
            expect (S::defaultListenDirectFor ("/Applications/Logic Pro.app", true));
            expect (S::defaultListenDirectFor ("C:\\Program Files\\Audacity\\audacity.exe", false));
            expect (S::defaultListenDirectFor ("C:\\Program Files\\AUDACITY\\Audacity.exe", false));
            expect (! S::defaultListenDirectFor ("C:\\Program Files\\REAPER\\reaper.exe", false));
            expect (! S::defaultListenDirectFor ("", false));
            expect (S::defaultListenDirectFor ("", true));

            const juce::StringArray names { "FBV Shortboard Mk II", "MIDIIN2 (FBV Shortboard Mk II)" };
            expectEquals (S::fbvStatusText (true, 2, 2, names), juce::String ("FBV: listening on FBV Shortboard Mk II, MIDIIN2 (FBV Shortboard Mk II)"));
            expectEquals (S::fbvStatusText (true, 2, 1, { names[0] }), juce::String ("FBV: listening on FBV Shortboard Mk II"));
            expect (S::fbvStatusText (true, 2, 0, {}).startsWith ("FBV: couldn't open the port"));
            expect (S::fbvStatusText (true, 2, 0, {}).length() <= 64);   // fits the status line unclipped
            expect (S::fbvStatusText (true, 2, 0, {}).endsWith ("host MIDI still works"));
            expectEquals (S::fbvStatusText (true, 0, 0, {}), juce::String ("FBV: not found, host MIDI works"));
            expectEquals (S::fbvStatusText (false, 2, 2, names), juce::String ("FBV: host MIDI only"));
            expectEquals (S::fbvStatusText (false, 0, 0, {}), juce::String ("FBV: host MIDI only"));
        }

        beginTest ("a reordered chain, the app's mapping and the user plugins survive the state");
        {
            PedalboardState state;
            state.applyPreset (FxPresets::factory()[2]);
            state.chain.move (TrackSlot::Reverb, 0);
            state.chain.move (TrackSlot::Delay, 5);
            juce::Array<juce::var> plugins;
            plugins.add (juce::var ("kept"));
            state.plugins = juce::var (plugins);
            MidiMapping mapping;
            MappingEntry entry;
            entry.used = true;
            entry.valid = true;
            entry.binding = { MidiBinding::Type::CC, 3, 77, TriggerMode::Press };
            entry.boardSlot = BoardSlot::A;
            entry.target = defaultBoardTarget (BoardSlot::A, BoardMode::Loop);
            entry.fxTarget = defaultBoardTarget (BoardSlot::A, BoardMode::Pedalboard);
            mapping.setEntry (0, entry);
            state.midiMapping = mapping.toVar();

            PedalboardState back;
            expect (back.fromStateText (state.toStateText()));
            expect (! back.chain.isStandard());
            expect (back.chain.stack == state.chain.stack);
            expect (back.chain.codes == state.chain.codes);
            expectEquals (back.chain.codes[0], (int) TrackSlot::Reverb);
            expectEquals (text (back.plugins), text (state.plugins));
            expectEquals (text (back.midiMapping), text (state.midiMapping));
            MidiMapping read;
            read.fromVar (back.midiMapping);
            expect (read.slotHasBinding (BoardSlot::A));
            const auto learned = cc (77, 127, 3);
            expect (read.isMapped (learned.bytes, 3));
        }

        beginTest ("garbage state and non-presets are refused");
        {
            PedalboardState state;
            expect (! state.fromStateText ("not json"));
            expect (! state.fromStateText ("{\"format\":\"something-else\"}"));
            expect (! state.fromStateText ({}));
            expectEquals (state.name, juce::String ("Pedalboard"));
        }
        folder.deleteRecursively();
    }
};

static PedalboardPresetsTest pedalboardPresetsTest;

//==============================================================================
/** An instance as the processor makes one: a core, a live handle and a block of audio. */
struct Instance
{
    explicit Instance (PedalboardLive& live) : registry (live), handle (live.add())
    {
        core.prepare (48000.0, 256);
        auto state = PedalboardChain::standard();
        for (auto& slot : state.stack)
            slot.bypassed = true;
        core.install (state);
        left.assign (256, 0.0f);
        right.assign (256, 0.0f);
        run (core, 1, left, right, phase);   // adopts the chain
    }
    ~Instance() { registry.remove (handle); }

    /** A block with host MIDI in it (`tapOn`: a CC press, as a track's MIDI would carry). */
    float block (const juce::MidiBuffer& midi = {})
    {
        core.routeMidi (midi, registry, *handle);
        return run (core, 1, left, right, phase);
    }

    PedalboardLive& registry;
    PedalboardLive::HandlePtr handle;
    PedalboardCore core;
    std::vector<float> left, right;
    double phase = 0.0;
};

juce::MidiBuffer pressOf (BoardSlot slot)
{
    juce::MidiBuffer midi;
    midi.addEvent (juce::MidiMessage::controllerEvent (1, FbvLoopMindProfile::ccFor (slot), 127), 0);
    midi.addEvent (juce::MidiMessage::controllerEvent (1, FbvLoopMindProfile::ccFor (slot), 0), 1);
    return midi;
}

class PedalboardLiveTest : public juce::UnitTest
{
public:
    PedalboardLiveTest() : juce::UnitTest ("PedalboardLive", kCategory) {}

    void runTest() override
    {
        beginTest ("the first instance is live, a new one is not");
        {
            PedalboardLive live;
            expectEquals (live.liveId(), 0);
            auto a = live.add();
            expect (live.isLive (*a));
            auto b = live.add();
            auto c = live.add();
            expect (live.isLive (*a));
            expect (! live.isLive (*b) && ! live.isLive (*c));
            expectEquals (live.count(), 3);
            live.remove (a);
            live.remove (b);
            live.remove (c);
            expectEquals (live.liveId(), 0);
            expectEquals (live.count(), 0);
            auto d = live.add();   // none was live: this one is
            expect (live.isLive (*d));
            live.remove (d);
        }

        beginTest ("clicking Live moves it; the direct port answers only the live instance");
        {
            PedalboardLive live;
            Instance a (live), b (live), c (live);
            expect (live.isLive (*a.handle));
            live.makeLive (*b.handle);   // the editor's Live button
            expect (live.isLive (*b.handle) && ! live.isLive (*a.handle));
            const auto press = cc (FbvLoopMindProfile::ccFor (BoardSlot::Delay), 127);
            const auto release = cc (FbvLoopMindProfile::ccFor (BoardSlot::Delay), 0);
            expect (live.deliverDirect (press.bytes, 3));
            expect (live.deliverDirect (release.bytes, 3));
            a.block(); b.block(); c.block();
            expectEquals (b.core.effectState (TrackSlot::Delay), 1);
            expectEquals (a.core.effectState (TrackSlot::Delay), 0);
            expectEquals (c.core.effectState (TrackSlot::Delay), 0);
        }

        beginTest ("with no blocks (a stopped host), idle() answers the direct port and the editor");
        {
            PedalboardLive live;
            Instance a (live);
            const auto press = cc (FbvLoopMindProfile::ccFor (BoardSlot::Delay), 127);
            const auto release = cc (FbvLoopMindProfile::ccFor (BoardSlot::Delay), 0);
            live.deliverDirect (press.bytes, 3);
            live.deliverDirect (release.bytes, 3);
            a.core.idle (*a.handle, 0);
            expectEquals (a.core.effectState (TrackSlot::Delay), 1);
            a.core.pressSlot (BoardSlot::Delay);   // a click on the tile
            a.core.idle (*a.handle, 0);
            expectEquals (a.core.effectState (TrackSlot::Delay), 0);
            // the hold clock moves with the elapsed time: HOLD BANK UP steps the preset
            const auto up = cc (FbvLoopMindProfile::ccFor (BoardSlot::BankUp), 127);
            const auto upOff = cc (FbvLoopMindProfile::ccFor (BoardSlot::BankUp), 0);
            live.deliverDirect (up.bytes, 3);
            a.core.idle (*a.handle, 0);
            a.core.idle (*a.handle, 48000 * 2);
            live.deliverDirect (upOff.bytes, 3);
            a.core.idle (*a.handle, 0);
            expectEquals (a.core.takePresetRequest().step, 1);
        }

        beginTest ("host MIDI at a non-live instance plays it and makes it live");
        {
            PedalboardLive live;
            Instance a (live), b (live);
            expect (live.isLive (*a.handle));
            b.block (pressOf (BoardSlot::Reverb));   // a switch pressed from b's track
            expect (live.isLive (*b.handle));
            expectEquals (b.core.effectState (TrackSlot::Reverb), 1);
            expectEquals (a.core.effectState (TrackSlot::Reverb), 0);
            // MIDI that is no board control does not move it
            juce::MidiBuffer note;
            note.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
            a.block (note);
            expect (live.isLive (*b.handle));
            // and the direct port now answers b
            const auto press = cc (FbvLoopMindProfile::ccFor (BoardSlot::B), 127);
            const auto release = cc (FbvLoopMindProfile::ccFor (BoardSlot::B), 0);
            live.deliverDirect (press.bytes, 3);
            live.deliverDirect (release.bytes, 3);
            a.block(); b.block();
            expectEquals (b.core.effectState (TrackSlot::Phaser), 1);
            expectEquals (a.core.effectState (TrackSlot::Phaser), 0);
        }

        beginTest ("closing the live instance hands live to the most recent one");
        {
            PedalboardLive live;
            auto a = live.add();
            auto b = live.add();
            auto c = live.add();
            auto d = live.add();
            live.makeLive (*b);
            live.makeLive (*d);
            live.makeLive (*c);   // the order of going live: a, b, d, c
            expect (live.isLive (*c));
            live.remove (d);      // not the live one: nothing moves
            expect (live.isLive (*c));
            live.remove (c);      // the most recently live of a, b is b
            expect (live.isLive (*b));
            live.remove (b);
            expect (live.isLive (*a));
            live.remove (a);
            expectEquals (live.liveId(), 0);
            expectEquals (live.count(), 0);
        }

        beginTest ("every instance keeps processing its own sound whether or not it is live");
        {
            PedalboardLive live;
            Instance a (live), b (live);
            a.block (pressOf (BoardSlot::Tap));   // a: Drive 1 on
            expectEquals (a.core.effectState (TrackSlot::Drive1), 1);
            expect (live.isLive (*a.handle));
            const auto loud = a.block();
            const auto dry = b.block();           // b: everything off, the guitar passes
            expect (! live.isLive (*b.handle));
            expect (loud > 0.0f && dry > 0.0f);
            expectWithinAbsoluteError (dry, 0.1f, 0.01f);
            expect (std::abs (loud - dry) > 0.001f, "the drive changes a's sound, b's stays dry");
            // the non-live instance still takes its own host MIDI without anyone else hearing it
            b.core.pressSlot (BoardSlot::Stomp);
            b.block();
            expectEquals (b.core.effectState (TrackSlot::Tremolo), 1);
            expectEquals (a.core.effectState (TrackSlot::Tremolo), 0);
        }
    }
};

static PedalboardLiveTest pedalboardLiveTest;

//==============================================================================
class PedalboardFbvPortTest : public juce::UnitTest
{
public:
    PedalboardFbvPortTest() : juce::UnitTest ("PedalboardFbvPort", kCategory) {}

    void runTest() override
    {
        juce::ScopedJuceInitialiser_GUI events;
        beginTest ("the plugin's own FBV input opens for its listeners and closes with the last");
        auto& fbv = PedalboardFbvPort::shared();
        const auto listed = []
        {
            for (const auto& d : juce::MidiInput::getAvailableDevices())
                if (d.name == kPort)
                    return true;
            return false;
        };
        const auto port = lmtest::VirtualMidiPort::create (kPort);
        for (int i = 0; port != nullptr && ! listed() && i < 10; ++i)
            port->settle();   // JUCE listed the inputs before this one existed
        if (port != nullptr)
            port->hide();
        if (port == nullptr || ! listed())
        {
            logMessage ("(no MIDI port to test with on this system: skipped)");
            return;
        }

        fbv.listen (1, true);
        fbv.listen (2, true);
        expect (fbv.openPortNames().contains (kPort));
        expectEquals (fbv.failedOpens(), 0);
        fbv.listen (1, false);
        expect (fbv.openPortNames().contains (kPort), "still open for the other instance");
        fbv.listen (2, false);
        expectEquals (fbv.openPorts(), 0);

        beginTest ("closed and opened while the board sends: a message being delivered finishes first");
        const auto instance = PedalboardLive::shared().add();
        std::atomic<bool> done { false };
        std::atomic<int> sent { 0 };
        std::thread board ([&]
        {
            for (int i = 0; ! done; ++i)
            {
                const auto message = cc (FbvLoopMindProfile::ccFor (BoardSlot::Delay), i % 2 == 0 ? 127 : 0);
                port->send (message.bytes, 3);
                sent.fetch_add (1);
            }
        });
        int rounds = 0;
        for (int i = 0; i < 100; ++i)
        {
            fbv.listen (1, true);
            rounds += fbv.openPorts() > 0 ? 1 : 0;
            for (const auto from = sent.load(); sent.load() < from + 20;)
                juce::Thread::yield();
            fbv.listen (1, false);
        }
        done = true;
        board.join();
        expectEquals (rounds, 100);
        RawMidi first;
        expect (instance->inbox.pop (first), "the live instance got the board's messages");
        PedalboardLive::shared().remove (instance);
    }

private:
    static constexpr auto kPort = "FBV LoopMind Test";
};

static PedalboardFbvPortTest pedalboardFbvPortTest;

//==============================================================================
class PedalboardRealtimeTest : public juce::UnitTest
{
public:
    PedalboardRealtimeTest() : juce::UnitTest ("PedalboardRealtime", kCategory) {}

    void runTest() override
    {
        beginTest ("process, MIDI, switches and the pedal never allocate");
        {
            PedalboardLive live;
            auto handle = live.add();
            PedalboardCore core;
            core.prepare (48000.0, 256);
            PedalboardState state;
            state.applyPreset (FxPresets::factory()[2]);   // Lead: drive, amp, cab, EQs, delay, room, reverb
            core.install (state.chain);
            std::vector<float> left (256), right (256);
            double phase = 0.0;
            run (core, 2, left, right, phase);   // adopts the chain

            std::vector<juce::MidiBuffer> blocks;
            for (const auto slot : BoardStomps::kPedalboardSlots)
                blocks.push_back (pressOf (slot));
            juce::MidiBuffer pedals;
            for (int i = 0; i < 12; ++i)
                pedals.addEvent (juce::MidiMessage::controllerEvent (1, i % 3 == 2 ? 35 : 34, (i * 11) % 128), i);
            blocks.push_back (pedals);
            juce::MidiBuffer toe;
            toe.addEvent (juce::MidiMessage::controllerEvent (1, 33, 127), 0);
            toe.addEvent (juce::MidiMessage::controllerEvent (1, 33, 0), 1);
            blocks.push_back (toe);
            // HOLD BANK UP / DOWN (a request for the message thread) and a switch from the editor
            blocks.push_back (pressOf (BoardSlot::BankUp));

            allocguard::reset();
            long long allocations = 0;
            float peak = 0.0f;
            bool finite = true;
            for (int round = 0; round < 6; ++round)
                for (const auto& midi : blocks)
                {
                    const allocguard::Scope scope;
                    core.routeMidi (midi, live, *handle);
                    core.pressSlot ((BoardSlot) (round % 8));
                    core.pressEffect (TrackSlot::Amp);
                    core.movePedal ((float) round / 6.0f, round % 2 == 0);
                    peak = std::max (peak, run (core, 1, left, right, phase));
                    for (const auto v : left)
                        finite = finite && std::isfinite (v);
                }
            allocations = allocguard::count();
            expectEquals (allocations, 0LL);
            expect (finite);
            expect (peak > 0.0f);
            expect (core.presses (BoardSlot::A) > 0u);
        }

        beginTest ("HOLD STOMP-REVERB fires at 600 ms on the audio thread without allocating");
        {
            PedalboardLive live;
            auto handle = live.add();
            PedalboardCore core;
            core.prepare (48000.0, 256);
            core.install (PedalboardChain::standard());
            std::vector<float> left (256), right (256);
            double phase = 0.0;
            run (core, 2, left, right, phase);
            int fired = 0;
            allocguard::reset();
            for (const auto slot : { BoardSlot::Stomp, BoardSlot::Modulation, BoardSlot::Delay, BoardSlot::Reverb })
            {
                juce::MidiBuffer down, up;
                down.addEvent (juce::MidiMessage::controllerEvent (1, FbvLoopMindProfile::ccFor (slot), 127), 0);
                up.addEvent (juce::MidiMessage::controllerEvent (1, FbvLoopMindProfile::ccFor (slot), 0), 0);
                {
                    const allocguard::Scope scope;
                    core.routeMidi (down, live, *handle);
                    run (core, 120, left, right, phase);
                    core.routeMidi (up, live, *handle);
                    run (core, 1, left, right, phase);
                }
                if (core.takePresetRequest().slot == (int) slot - (int) BoardSlot::Stomp)
                    ++fired;
            }
            expectEquals (allocguard::count(), 0LL);
            expectEquals (fired, 4);
        }

        beginTest ("a chain swapped in while playing allocates nothing on the audio thread");
        {
            PedalboardCore core;
            core.prepare (48000.0, 256);
            PedalboardState first, second;
            first.applyPreset (FxPresets::factory()[0]);
            second.applyPreset (FxPresets::factory()[3]);
            core.install (first.chain);
            std::vector<float> left (256), right (256);
            double phase = 0.0;
            run (core, 2, left, right, phase);
            for (int swap = 0; swap < 4; ++swap)
            {
                core.install (swap % 2 == 0 ? second.chain : first.chain);   // message thread: builds and prepares
                allocguard::reset();
                {
                    const allocguard::Scope scope;
                    run (core, 3, left, right, phase);   // audio thread: takes it
                }
                expectEquals (allocguard::count(), 0LL);
                core.collectGarbage();                  // message thread: frees the old one
            }
            expectEquals (core.currentChain().size(), kTrackChainSize);
        }

        beginTest ("the pedal moves the wah, the volume and what it is aimed at");
        {
            PedalboardCore core;
            core.prepare (48000.0, 256);
            core.install (PedalboardChain::standard());
            std::vector<float> left (256), right (256);
            double phase = 0.0;
            run (core, 2, left, right, phase);
            // power-up: VOL position, a volume on the input
            pedalTo (core, 35, 64);
            const auto half = run (core, 6, left, right, phase);
            pedalTo (core, 35, 127);
            const auto full = run (core, 6, left, right, phase);
            expect (half < full * 0.5f);
            // WAH position with the wah on its switch: the latched wah follows the pedal
            auto table = core.assignments();
            table[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::A] = (int) TrackSlot::Wah;
            core.setAssignments (table);
            tap (core, BoardSlot::A);
            pedalTo (core, 34, 100);
            run (core, 1, left, right, phase);
            expectEquals (core.effectState (TrackSlot::Wah), 1);
            expect (core.wahLatched());
            // GAIN aims the pedal at Drive 1's drive
            tap (core, BoardSlot::BankUp);   // BANK UP = GAIN by default (a tap on release)
            run (core, 1, left, right, phase);
            expect (core.pedalAim() == PedalAim::Gain);
            pedalTo (core, 34, 127);
            const auto drive = core.readEffect (TrackSlot::Drive1);
            expect (drive.has_value());
            if (drive)
                expectWithinAbsoluteError (drive->values[DriveParam::Drive], fxTypeInfo (FxType::Drive).parameters[DriveParam::Drive].maximum, 0.01f);
            tap (core, BoardSlot::BankUp);   // pressed again: released back to the wah
            expect (core.pedalAim() == PedalAim::Wah);
        }
    }
};

static PedalboardRealtimeTest pedalboardRealtimeTest;
} // namespace
