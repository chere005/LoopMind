// The board's effects banks, the Logic-style pedalboard effects (Drive 1/2, Phaser, Tremolo,
// Auto-Funk, Whammy) and the per-scene loop rule. Offline; every callback runs under the
// allocation guard.

#include "TestRig.h"
#include "ToneRig.h"
#include "model/BoardController.h"
#include "model/Project.h"

#include <cmath>
#include <numbers>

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

/** A board action through the engine, as a user-mapped switch sends it: the FX banks (BANK
    and presets 1-4 of a bank) are reached only through user mappings since the two-mode board. */
void post (Rig& rig, Action action)
{
    rig.engine->postAction (action);
    rig.block (1);
}

/** The live track's stack as the board sees it (live bypass and parameter moves included). */
std::optional<FxSlotConfig> liveSlot (const Engine& engine, const ProjectInfo& project, FxType type, int instance = 0)
{
    int seen = 0;
    for (const auto& slot : ProjectIO::liveTrackFx (engine, project, 0, 0))
        if (slot.type == type && seen++ == instance)
            return slot;
    return std::nullopt;
}

int indexOf (const FxStackConfig& stack, FxType type, int instance = 0)
{
    int seen = 0;
    for (size_t i = 0; i < stack.size(); ++i)
        if (stack[i].type == type && seen++ == instance)
            return (int) i;
    return -1;
}

/** Hann-windowed DFT peak search: the dominant frequency of `x` near `around` (Hz). */
double peakFrequency (const std::vector<float>& x, double rate, double around, double span)
{
    const auto n = x.size();
    double best = around, bestPower = -1.0;
    for (double f = around - span; f <= around + span; f += 0.02)
    {
        double re = 0.0, im = 0.0;
        const auto w = 2.0 * std::numbers::pi * f / rate;
        for (size_t i = 0; i < n; ++i)
        {
            const auto window = 0.5 - 0.5 * std::cos (2.0 * std::numbers::pi * (double) i / (double) (n - 1));
            re += window * x[i] * std::cos (w * (double) i);
            im -= window * x[i] * std::sin (w * (double) i);
        }
        const auto power = re * re + im * im;
        if (power > bestPower)
        {
            bestPower = power;
            best = f;
        }
    }
    return best;
}

double cents (double f, double reference) { return 1200.0 * std::log2 (f / reference); }

std::vector<float> sine (double hz, double rate, double seconds, float amplitude = 0.4f)
{
    std::vector<float> x ((size_t) (seconds * rate));
    for (size_t i = 0; i < x.size(); ++i)
        x[i] = amplitude * (float) std::sin (2.0 * std::numbers::pi * hz * (double) i / rate);
    return x;
}

/** Runs a one-slot stack over a mono signal (both channels), returning the left channel. */
std::vector<float> run (const FxSlotConfig& slot, const std::vector<float>& input, double rate = 48000.0)
{
    return tonerig::render ({ slot }, input, rate, 128).audio.left;
}

//==============================================================================
class NewEffectsTest final : public juce::UnitTest
{
public:
    NewEffectsTest() : juce::UnitTest ("PedalboardFx", "Mixer FX") {}

    void runTest() override
    {
        for (const auto type : { FxType::Phaser, FxType::Tremolo, FxType::AutoFunk, FxType::Whammy })
        {
            const auto& info = fxTypeInfo (type);
            beginTest (juce::String (info.name) + ": finite at every extreme, allocation-free, 0 latency, round trip");
            for (int variant = 0; variant < 3; ++variant)
            {
                auto slot = defaultFxSlot (type);
                for (int p = 0; p < info.numParameters; ++p)
                {
                    const auto& spec = info.parameters[(size_t) p];
                    slot.values[(size_t) p] = variant == 0 ? spec.minimum : variant == 1 ? spec.maximum : spec.initial;
                }
                MixerFxStack stack ({ slot });
                stack.prepare (48000.0, 128);
                stack.setHostTempo (128.0);
                expectEquals (stack.latencySamples(), 0);

                tonerig::Noise noise;
                std::vector<float> left (128), right (128);
                bool finite = true;
                float peak = 0.0f;
                const auto before = allocguard::count();
                for (int block = 0; block < 750; ++block)   // 2 s
                {
                    for (size_t i = 0; i < left.size(); ++i)
                    {
                        const auto level = block % 100 < 50 ? 0.6f : 0.02f;   // loud / quiet: the envelope moves
                        left[i] = level * noise.next();
                        right[i] = level * noise.next();
                    }
                    if (block == 300 && type == FxType::Whammy)
                        stack.setEffectParameter (FxType::Whammy, WhammyParam::Pedal, 1.0f - slot.values[WhammyParam::Pedal]);
                    float* channels[] { left.data(), right.data() };
                    {
                        allocguard::Scope guard;
                        stack.process (channels, 2, (int) left.size());
                    }
                    for (size_t i = 0; i < left.size(); ++i)
                    {
                        finite = finite && std::isfinite (left[i]) && std::isfinite (right[i]);
                        peak = std::max ({ peak, std::abs (left[i]), std::abs (right[i]) });
                    }
                }
                expectEquals (allocguard::count() - before, 0LL);
                expect (finite);
                expectLessThan (peak, 8.0f);
            }

            auto edited = defaultFxSlot (type);
            for (int p = 0; p < info.numParameters; ++p)
            {
                const auto& spec = info.parameters[(size_t) p];
                edited.values[(size_t) p] = spec.numChoices > 0 ? (float) (spec.numChoices - 1)
                                                                : spec.minimum + 0.25f * (spec.maximum - spec.minimum);
            }
            edited.mix = 0.7f;
            edited.bypassed = true;
            const auto back = ProjectIO::fxStackFromJson (ProjectIO::fxStackToJson ({ edited }));
            expect (back.size() == 1 && back.front() == edited, "save / load keeps every parameter");
            expect (fxTypeFromId (info.id) == type);
        }

        beginTest ("Tremolo synced to the scene tempo: a 1/4 square at 120 BPM gates twice a second");
        {
            auto slot = defaultFxSlot (FxType::Tremolo);
            slot.values[TremoloParam::Depth] = 1.0f;
            slot.values[TremoloParam::Shape] = 1.0f;   // square
            slot.values[TremoloParam::Sync] = 2.0f;    // 1/4
            slot.values[TremoloParam::Stereo] = 0.0f;
            MixerFxStack stack ({ slot });
            stack.prepare (48000.0, 128);
            stack.setHostTempo (120.0);
            std::vector<float> x (48000, 0.5f), y (48000, 0.5f);
            for (size_t offset = 0; offset < x.size(); offset += 128)
            {
                float* channels[] { x.data() + offset, y.data() + offset };
                stack.process (channels, 2, 128);
            }
            // count the gate's falling edges in one second
            int edges = 0;
            for (size_t i = 1; i < x.size(); ++i)
                edges += x[i - 1] > 0.25f && x[i] <= 0.25f ? 1 : 0;
            expectEquals (edges, 2);
        }

        beginTest ("Auto-Funk: a harder pick opens the filter further (band up)");
        {
            auto slot = defaultFxSlot (FxType::AutoFunk);
            slot.values[AutoFunkParam::Filter] = 0.0f;   // band-pass, sweeping up
            // centroid proxy: high-passed energy share of the output for a soft and a hard pick
            const auto brightness = [&] (float level)
            {
                tonerig::Noise noise;
                std::vector<float> x (24000);
                for (auto& v : x)
                    v = level * noise.next();
                const auto y = run (slot, x);
                double all = 0.0, high = 0.0;
                for (size_t i = 12000; i < y.size(); ++i)
                {
                    all += (double) y[i] * y[i];
                    const auto d = y[i] - y[i - 1];
                    high += (double) d * d;
                }
                return high / std::max (1.0e-12, all);
            };
            expectGreaterThan (brightness (0.5f), 1.5 * brightness (0.005f));
        }
    }
};

//==============================================================================
class DriveLevelTest final : public juce::UnitTest
{
public:
    DriveLevelTest() : juce::UnitTest ("DriveLevels", "Mixer FX") {}

    void runTest() override
    {
        // Each alone sits at unity against bypass (measured -0.04 / -0.03 dB) and the two are
        // matched; the Tube Screamer model passes the lows clean under its 720 Hz hump, so the
        // second drive still lifts the stack: about +1.5 dB over one alone.
        beginTest ("Drive 1 / Drive 2: each alone about unity, matched; both on 1-2 dB over one");
        {
            constexpr double rate = 48000.0;
            const auto di = tonerig::diGuitar (rate);
            const auto loudness = [&] (bool first, bool second)
            {
                auto one = driveInstance (0), two = driveInstance (1);
                one.bypassed = ! first;
                two.bypassed = ! second;
                return tonerig::integratedLufs (tonerig::render ({ one, two }, di, rate).audio, rate);
            };
            const auto bypass = loudness (false, false);
            const auto d1 = loudness (true, false);
            const auto d2 = loudness (false, true);
            const auto both = loudness (true, true);
            logMessage ("LUFS bypass " + juce::String (bypass, 2) + ", Drive 1 " + juce::String (d1, 2)
                        + ", Drive 2 " + juce::String (d2, 2) + ", both " + juce::String (both, 2));
            expectWithinAbsoluteError (d1 - bypass, 0.0, 0.75);   // about unity
            expectWithinAbsoluteError (d2 - bypass, 0.0, 0.75);
            expectWithinAbsoluteError (d1 - d2, 0.0, 0.5);
            const auto stacked = both - std::max (d1, d2);
            expectGreaterOrEqual (stacked, 1.0);
            expectLessOrEqual (stacked, 2.0);
            expectGreaterOrEqual (both - bypass, 1.0);
            expectLessOrEqual (both - bypass, 2.5);
            expect (fxSlotLabel ({ driveInstance (0), driveInstance (1) }, 0) == "Drive 1");
            expect (fxSlotLabel ({ driveInstance (0), driveInstance (1) }, 1) == "Drive 2");
        }
    }
};

//==============================================================================
class WhammyTest final : public juce::UnitTest
{
public:
    WhammyTest() : juce::UnitTest ("Whammy", "Mixer FX") {}

    void runTest() override
    {
        constexpr double rate = 48000.0;
        const auto input = sine (220.0, rate, 1.5);
        const auto settled = [] (const std::vector<float>& y)
        {
            return std::vector<float> (y.begin() + (std::ptrdiff_t) (0.5 * rate), y.end());
        };

        beginTest ("+1 oct at the toe: 220 Hz in, 440 Hz out within 10 cents");
        {
            auto slot = defaultFxSlot (FxType::Whammy);
            slot.values[WhammyParam::Mode] = 0.0f;   // +1 oct
            slot.values[WhammyParam::Pedal] = 1.0f;
            const auto f = peakFrequency (settled (run (slot, input)), rate, 440.0, 15.0);
            logMessage ("+12 st: " + juce::String (f, 2) + " Hz (" + juce::String (cents (f, 440.0), 2) + " cents)");
            expectWithinAbsoluteError (cents (f, 440.0), 0.0, 10.0);
        }

        beginTest ("-1 oct and +5th land on their intervals");
        {
            auto slot = defaultFxSlot (FxType::Whammy);
            slot.values[WhammyParam::Pedal] = 1.0f;
            slot.values[WhammyParam::Mode] = 2.0f;   // -1 oct
            const auto down = peakFrequency (settled (run (slot, input)), rate, 110.0, 8.0);
            expectWithinAbsoluteError (cents (down, 110.0), 0.0, 10.0);
            slot.values[WhammyParam::Mode] = 4.0f;   // +5th
            const auto fifth = peakFrequency (settled (run (slot, input)), rate, 220.0 * std::pow (2.0, 7.0 / 12.0), 10.0);
            expectWithinAbsoluteError (cents (fifth, 220.0 * std::pow (2.0, 7.0 / 12.0)), 0.0, 10.0);
        }

        beginTest ("the Mix knob: 0 % is the dry input at the toe, 50 % holds both the note and its octave");
        {
            auto slot = defaultFxSlot (FxType::Whammy);
            expectWithinAbsoluteError (slot.values[WhammyParam::Mix], 100.0f, 1e-6f);   // older saves: fully wet
            slot.values[WhammyParam::Mode] = 0.0f;   // +1 oct
            slot.values[WhammyParam::Pedal] = 1.0f;
            slot.values[WhammyParam::Mix] = 0.0f;
            const auto dry = settled (run (slot, input));
            const auto in = settled (input);
            float worst = 0.0f;
            for (size_t i = 0; i < std::min (dry.size(), in.size()); ++i)
                worst = std::max (worst, std::abs (dry[i] - in[i]));
            expectLessThan (worst, 1.0e-3f);
            slot.values[WhammyParam::Mix] = 50.0f;
            const auto both = settled (run (slot, input));
            expectWithinAbsoluteError (cents (peakFrequency (both, rate, 220.0, 15.0), 220.0), 0.0, 10.0);
            expectWithinAbsoluteError (cents (peakFrequency (both, rate, 440.0, 15.0), 440.0), 0.0, 10.0);
        }

        beginTest ("heel down is the unshifted, undelayed input");
        {
            auto slot = defaultFxSlot (FxType::Whammy);
            slot.values[WhammyParam::Mode] = 0.0f;
            slot.values[WhammyParam::Pedal] = 0.0f;
            const auto y = run (slot, input);
            float worst = 0.0f;
            for (size_t i = 0; i < y.size(); ++i)
                worst = std::max (worst, std::abs (y[i] - input[i]));
            expectLessThan (worst, 1.0e-6f);
            expectGreaterThan (whammyNominalLatencyMs(), 0.0);   // the shifted path's delay, shown in the slot
        }
    }
};

//==============================================================================
class BoardBanksTest final : public juce::UnitTest
{
public:
    BoardBanksTest() : juce::UnitTest ("BoardBanks", "MIDI") {}

    void runTest() override
    {
        beginTest ("the internal FX banks: presets 1-4 and three effects banks, wrapping 1-4 without user presets");
        {
            Rig rig (1000, 4);
            ProjectInfo project;
            BoardController controller (*rig.engine, project, juce::File());
            expectEquals (controller.bank(), 0);
            expectEquals (controller.bankCount(), 4);
            expect (controller.presetName (0) == "Clean");
            expectEquals (controller.presetIndex (0, 3), 3);
            expectEquals (controller.presetIndex (4, 0), -1);   // no bank 5 without saved presets
            expect (BoardController::effectName (1, 0) == "Drive 1" && BoardController::effectName (1, 1) == "Drive 2");
            expect (BoardController::effectName (1, 2) == "Delay" && BoardController::effectName (1, 3) == "Reverb");
            expect (BoardController::effectName (2, 0) == "Phaser" && BoardController::effectName (2, 1) == "Tremolo");
            expect (BoardController::effectName (2, 2) == "Chorus" && BoardController::effectName (2, 3) == "Auto-Funk");
            expect (BoardController::effectName (3, 0) == "Whammy" && BoardController::effectName (3, 1) == "Compressor");
            expect (BoardController::effectName (3, 2) == "Wah latch" && BoardController::effectName (3, 3) == "Room");
            post (rig, Action::NextPresetBank);
            expectEquals (controller.bank(), 1);
            post (rig, Action::PrevPresetBank);
            post (rig, Action::PrevPresetBank);   // wraps to bank 4
            expectEquals (controller.bank(), 3);
            post (rig, Action::NextPresetBank);   // and up again to bank 1
            expectEquals (controller.bank(), 0);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("with saved presets, banks 5+ hold them, four per bank");
        {
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getChildFile ("LoopMindBanks_" + juce::Uuid().toString());
            juce::String error;
            for (const auto* presetName : { "Mine 1", "Mine 2", "Mine 3", "Mine 4", "Mine 5" })
                expect (FxPresets::saveUser (folder, presetName, trackChain(), error), error);
            Rig rig (1000, 4);
            ProjectInfo project;
            BoardController controller (*rig.engine, project, folder);
            expectEquals (controller.bankCount(), 6);
            expectEquals (controller.presetIndex (4, 0), 4);
            expectEquals (controller.presetIndex (5, 0), 8);
            expectEquals (controller.presetIndex (5, 1), -1);
            folder.deleteRecursively();
        }

        beginTest ("an effects switch flips its slot in the chain: nothing inserted, nothing moved");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            ProjectInfo project;
            ProjectIO::installTrackChains (engine, project);
            BoardController controller (engine, project, juce::File());
            controller.loadStartupSound();   // Clean: compressor, amp, cab...
            rig.block (1);
            const auto* chain = engine.getTrackChain (0);
            post (rig, Action::NextPresetBank);                 // bank 2: Drive 1 / Drive 2 / Delay / Reverb
            expectEquals (controller.effectState (1, 0), 0);   // there, switched off

            post (rig, Action::RecallPreset1);                 // switch 1: Drive 1 on (audio thread, no rebuild)
            controller.update();
            rig.block (1);
            const auto& stack = project.trackFx[0];
            expect (isTrackChain (stack), "still the full chain in order");
            expect (! stack[TrackSlot::Drive1].bypassed);
            expect (stack[TrackSlot::Compressor].type == FxType::Compressor && TrackSlot::Compressor < TrackSlot::Drive1);
            expectEquals (controller.effectState (1, 0), 1);
            expect (engine.getTrackChain (0) == chain, "the live stack was switched, not rebuilt");

            post (rig, Action::RecallPreset1);                 // again: off, settings kept
            controller.update();
            expectEquals (controller.effectState (1, 0), 0);
            expect (project.trackFx[0][TrackSlot::Drive1].bypassed);
            post (rig, Action::RecallPreset1);
            controller.update();
            expectEquals (controller.effectState (1, 0), 1);
            expect (isTrackChain (project.trackFx[0]));
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("Drive 2 alone: Drive 1 stays off at its tuned defaults");
        {
            Rig rig (1000, 4);
            ProjectInfo project;
            ProjectIO::installTrackChains (*rig.engine, project);
            BoardController controller (*rig.engine, project, juce::File());
            controller.loadStartupSound();
            rig.block (1);
            post (rig, Action::NextPresetBank);
            post (rig, Action::RecallPreset2);                 // switch 2: Drive 2
            controller.update();
            rig.block (1);
            const auto& stack = project.trackFx[0];
            expect (isTrackChain (stack));
            expect (stack[TrackSlot::Drive1].bypassed && ! stack[TrackSlot::Drive2].bypassed);
            expect (stack[TrackSlot::Drive1] == [] { auto d = driveInstance (0); d.bypassed = true; return d; }());
            expect (stack[TrackSlot::Drive2] == driveInstance (1));
            expectEquals (controller.effectState (1, 0), 0);
            expectEquals (controller.effectState (1, 1), 1);
        }

        beginTest ("the tap delay action (FBV TAP before 2.5.0) sets the delay time only; the chain's delay stays off until switched on");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            ProjectInfo project;
            ProjectIO::installTrackChains (engine, project);
            BoardController controller (engine, project, juce::File());
            controller.loadStartupSound();
            rig.block (1);
            const auto tempo = engine.transport().bpm.load();
            post (rig, Action::TapDelay);
            rig.run (498);
            post (rig, Action::TapDelay);                 // 500 ms apart at 1 kHz
            controller.update();
            rig.block (1);
            auto delay = liveSlot (engine, project, FxType::Delay);
            expect (delay.has_value());
            if (delay)
            {
                expect (delay->bypassed, "TAP never turns the delay on");
                expectWithinAbsoluteError (delay->values[DelayParam::Time], 500.0f, 1.0f);
            }
            expectEquals (engine.transport().bpm.load(), tempo);   // never the transport tempo

            post (rig, Action::NextPresetBank);
            post (rig, Action::RecallPreset3);                 // bank 2 switch 3: on
            controller.update();
            rig.run (100);
            post (rig, Action::TapDelay);
            rig.run (248);
            post (rig, Action::TapDelay);                 // 250 ms
            delay = liveSlot (engine, project, FxType::Delay);
            expect (delay.has_value() && ! delay->bypassed);
            if (delay)
                expectWithinAbsoluteError (delay->values[DelayParam::Time], 250.0f, 1.0f);
            expect (isTrackChain (ProjectIO::liveTrackFx (engine, project, 0, 0)));
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("bank 4: Whammy takes the pedal while on, the pedal returns to VOL when it is off");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            ProjectInfo project;
            BoardController controller (engine, project, juce::File());
            controller.loadStartupSound();
            rig.block (1);
            for (int i = 0; i < 3; ++i)
                post (rig, Action::NextPresetBank);             // bank 4
            expectEquals (controller.bank(), 3);
            ccAt (rig, 35, 127);
            post (rig, Action::RecallPreset1);                 // switch 1: Whammy, first in the chain
            controller.update();
            rig.block (1);
            expectEquals (indexOf (project.trackFx[0], FxType::Whammy), 0);
            expectEquals (controller.effectState (3, 0), 1);

            ccAt (rig, 35, 32);              // the pedal now bends the Whammy, not the input volume
            auto whammy = liveSlot (engine, project, FxType::Whammy);
            expect (whammy.has_value());
            if (whammy)
                expectWithinAbsoluteError (whammy->values[WhammyParam::Pedal], 32.0f / 127.0f, 1.0e-4f);
            expectWithinAbsoluteError (engine.getInputPedalGain(), 1.0f, 1.0e-6f);

            post (rig, Action::RecallPreset1);                 // Whammy off: VOL again
            controller.update();
            ccAt (rig, 35, 64);
            expectWithinAbsoluteError (engine.getInputPedalGain(), (64.0f / 127.0f) * (64.0f / 127.0f), 1.0e-6f);
            whammy = liveSlot (engine, project, FxType::Whammy);
            expect (whammy.has_value() && whammy->bypassed);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("bank 4: the wah latch engages a wah without the toe switch; the pedal drives it");
        {
            Rig rig (1000, 4);
            auto& engine = *rig.engine;
            ProjectInfo project;
            BoardController controller (engine, project, juce::File());
            controller.loadStartupSound();
            rig.block (1);
            for (int i = 0; i < 3; ++i)
                post (rig, Action::NextPresetBank);
            post (rig, Action::RecallPreset3);                 // switch 3: wah latch
            controller.update();
            rig.block (1);
            expect (engine.transport().wahLatched.load());
            expect (! engine.fbv().pedalWah());   // still VOL mode
            expectEquals (controller.effectState (3, 2), 1);
            ccAt (rig, 35, 100);
            auto wah = liveSlot (engine, project, FxType::Wah);
            expect (wah.has_value() && ! wah->bypassed);
            if (wah)
                expectWithinAbsoluteError (wah->values[0], 100.0f / 127.0f, 1.0e-4f);

            post (rig, Action::RecallPreset3);                 // release the latch: wah bypassed, the pedal is VOL again
            controller.update();
            expect (! engine.transport().wahLatched.load());
            wah = liveSlot (engine, project, FxType::Wah);
            expect (wah.has_value() && wah->bypassed);
            ccAt (rig, 35, 127);
            expectWithinAbsoluteError (engine.getInputPedalGain(), 1.0f, 1.0e-6f);
            expectEquals (rig.callbackAllocations, 0LL);
        }
    }
};

//==============================================================================
class SceneLoopsTest final : public juce::UnitTest
{
public:
    SceneLoopsTest() : juce::UnitTest ("SceneLoops", "LoopMind") {}

    void runTest() override
    {
        beginTest ("each scene's first loop sets that scene's length and BPM; the click follows the active scene");
        {
            Rig r;
            r.sizes = { 128 };
            r.run (256);
            const auto& ts = r.engine->transport();

            r.cycle (0, 0);
            r.run (128);
            const auto start0 = r.anchor (0, 0);
            r.runTo (start0 + 96000);   // 2.0 s
            r.cycle (0, 0);
            r.run (128);
            expectEquals ((juce::int64) ts.sceneLength[0].load(), (juce::int64) 96000);
            const auto bpm0 = ts.sceneBpm[0].load();
            expect (bpm0 >= 70.0 && bpm0 <= 160.0);
            expectEquals (ts.activeScene.load(), 0);
            expectWithinAbsoluteError (ts.bpm.load(), bpm0, 1.0e-9);

            r.cycle (1, 1);             // scene 2 is empty: free length again, starts now
            r.run (128);
            const auto start1 = r.anchor (1, 1);
            expectGreaterThan ((juce::int64) start1, (juce::int64) start0 + 96000);
            r.runTo (start1 + 75000);
            r.cycle (1, 1);
            r.run (128);
            expectEquals ((juce::int64) ts.sceneLength[1].load(), (juce::int64) 75000);
            expectEquals ((juce::int64) ts.sceneLength[0].load(), (juce::int64) 96000);
            const auto bpm1 = ts.sceneBpm[1].load();
            expect (bpm1 >= 70.0 && bpm1 <= 160.0);
            expect (std::abs (bpm1 - bpm0) > 1.0);
            expectEquals (ts.activeScene.load(), 1);
            expectWithinAbsoluteError (ts.bpm.load(), bpm1, 1.0e-9);

            // launching scene 1 while scene 2 plays waits for scene 2's loop boundary
            r.post (Command::Type::StopTrack, 0);
            r.run (2000);
            expect (r.state (0, 0) == ClipState::Stopped);
            const auto press = r.pos() + 1000;
            r.runTo (press);
            r.post (Command::Type::LaunchScene, 0, 0);
            r.run (128);
            const auto boundary = start1 + ((press - start1 + 74999) / 75000) * 75000;
            r.runTo (boundary - 1);
            expectEquals (ts.activeScene.load(), 1);
            expect (r.state (0, 0) == ClipState::Stopped);
            r.runTo (boundary + 128);
            expectEquals (ts.activeScene.load(), 0);
            expectWithinAbsoluteError (ts.bpm.load(), bpm0, 1.0e-9);
            expect (r.state (0, 0) == ClipState::Playing);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("scene loops round-trip; projects from before give each scene with clips its shortest clip");
        {
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getChildFile ("LoopMindSceneLoops_" + juce::Uuid().toString());
            std::vector<float> audio (60000, 0.1f);
            const float* ptrs[] { audio.data() };
            {
                Rig r;
                expect (r.engine->installClip (0, 0, ptrs, 1, 45000));
                expect (r.engine->installClip (1, 0, ptrs, 1, 30000));
                expect (r.engine->installClip (0, 2, ptrs, 1, 60000));
                r.post (Command::Type::SetSceneLoop, 0, 0, 15000, 0.0);   // e.g. a half-length first loop
                r.run (64);
                ProjectInfo info;
                juce::String error;
                expect (ProjectIO::save (*r.engine, info, folder, error), error);
            }
            const auto check = [&] (const juce::String& what, int64_t scene1)
            {
                Rig r;
                ProjectInfo loaded;
                juce::String error;
                expect (ProjectIO::load (*r.engine, loaded, folder, error), error);
                r.run (64);
                const auto& ts = r.engine->transport();
                expectEquals ((juce::int64) ts.sceneLength[0].load(), (juce::int64) scene1, what);
                expectEquals ((juce::int64) ts.sceneLength[1].load(), (juce::int64) 0, what);
                expectEquals ((juce::int64) ts.sceneLength[2].load(), (juce::int64) 60000, what);
            };
            check ("saved", 15000);

            const auto manifest = folder.getChildFile (ProjectIO::kProjectFileName);
            auto root = juce::JSON::parse (manifest.loadFileAsString());
            expect (root.hasProperty ("sceneLoops"));
            root.getDynamicObject()->removeProperty ("sceneLoops");
            expect (manifest.replaceWithText (juce::JSON::toString (root)));
            check ("migrated", 30000);   // the shortest clip of scene 1
            folder.deleteRecursively();
        }
    }
};

NewEffectsTest newEffectsTest;
DriveLevelTest driveLevelTest;
WhammyTest whammyTest;
BoardBanksTest boardBanksTest;
SceneLoopsTest sceneLoopsTest;
} // namespace
