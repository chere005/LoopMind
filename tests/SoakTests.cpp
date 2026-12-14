// Long-run (soak) regression tests: the FX chains and the engine at a 32-sample block over
// a repeating DI programme with pedal automation (SoakRig.h; LoopMindRender --soak runs the
// same checks for minutes). Every factory preset and every effect at extreme settings must
// stay finite, must not build up (the same input second must not get louder cycle after
// cycle) and the quiet gaps must stay quiet. A non-finite effect state is reset, a fully
// bypassed effect costs nothing, and the engine reports its callback load.

#include "SoakRig.h"
#include "TestRig.h"
#include "engine/CabIrLibrary.h"
#include "engine/NamModel.h"
#include "model/FxPresets.h"

#include <juce_core/juce_core.h>

namespace
{
using namespace lm;

class SoakFxTest : public juce::UnitTest
{
public:
    SoakFxTest() : juce::UnitTest ("SoakFx", "Soak") {}

    void runTest() override
    {
        constexpr double rate = 48000.0;
        const auto prog = soak::programme (rate, -62.0f, true);   // 12 s cycle
        NamLibrary::instance().scan();

        beginTest ("factory presets: two cycles at 32 samples with pedal automation stay finite, level and quiet");
        for (const auto& preset : FxPresets::factory())
        {
            const auto r = soak::run (preset.stack, {}, prog, { 2.0 * prog.seconds(), 32, true, false });
            logMessage (preset.name + ": peak " + juce::String (20.0 * std::log10 (std::max (1.0e-9f, r.peak)), 1)
                        + " dBFS, growth " + juce::String (r.growthDb, 1) + " dB, gap " + juce::String (r.gapFirstDb, 1)
                        + " -> " + juce::String (r.gapLastDb, 1) + " dBFS");
            expectEquals (r.nonFinite, 0LL, preset.name + " produced non-finite samples");
            expectLessThan (r.peak, 2.0f, preset.name + " peaks far above full scale");
            expectLessThan (r.growthDb, 3.0, preset.name + " gets louder cycle after cycle");
            expectLessThan (r.gapLastDb - r.gapFirstDb, 3.0, preset.name + ": noise in the gaps builds up");
            // The factory gate is off. Exercise hum suppression separately with it enabled.
            auto gated = preset.stack;
            gated[TrackSlot::Amp].values[AmpParam::Gate] = 5.0f;
            const auto quiet = soak::run (gated, {}, prog, { 2.0 * prog.seconds(), 32, true, false });
            expectLessThan (quiet.gapLastDb, -55.0, preset.name + ": Gate 5 passes noise in the gaps");
        }

        beginTest ("every effect at extreme settings (and the whole board at once) stays finite and does not build up");
        for (const auto& [label, stack] : soak::extremeStacks (NamLibrary::idForName ("73 Twin Reverb V 555 DI 2.nam"),
                                                             CabIrLibrary::idForName ("TF MESA ST 4X12A V30 57 3 - Enhanced.wav")))
        {
            const juce::String name (label);
            // LoopMindRender --soak runs every variant and cabinet; here the extremes, the amps flat
            // out and one cabinet of each kind (designed, user IR, measured AK).
            if (label.ends_with (" alt") || label.ends_with (" alt2") || (label.starts_with ("Amp ") && label.ends_with (" min"))
                || (label.starts_with ("Cab ") && label != std::string ("Cab ") + kCabinetNames[0]
                    && label != std::string ("Cab ") + kCabinetNames[kUserIrCabinet] && label != std::string ("Cab ") + kCabinetNames[kFirstAkCabinet]))
                continue;
            const auto r = soak::run (stack, {}, prog, { 2.0 * prog.seconds(), 32, true, false });
            expectEquals (r.nonFinite, 0LL, name + " produced non-finite samples");
            expectLessThan (r.growthDb, 3.0, name + " gets louder cycle after cycle");
            expectLessThan (r.gapLastDb - r.gapFirstDb, 3.0, name + ": noise in the gaps builds up");
        }

        beginTest ("an effect whose state goes non-finite is reset: one bad block, then clean audio again");
        {
            auto delay = defaultFxSlot (FxType::Delay);
            delay.values = { 300.0f, 0.92f, 8000.0f };
            delay.mix = 0.5f;
            auto phaser = defaultFxSlot (FxType::Phaser);
            phaser.values[PhaserParam::Feedback] = 0.85f;
            MixerFxStack stack ({ defaultFxSlot (FxType::Amp), phaser, delay, defaultFxSlot (FxType::Reverb) });
            stack.prepare (rate, 32);
            std::array<float, 32> left {}, right {};
            int64_t clock = 0;
            const auto block = [&] (bool poison)
            {
                for (size_t i = 0; i < left.size(); ++i, ++clock)
                    left[i] = right[i] = poison && i == 7 ? std::numeric_limits<float>::quiet_NaN()
                                                          : prog.audio[(size_t) clock % prog.audio.size()];
                float* channels[] { left.data(), right.data() };
                allocguard::Scope guard;
                stack.process (channels, 2, 32);
            };
            for (int b = 0; b < 1500; ++b)
                block (false);
            block (true);
            block (false);   // the delay's echo of the bad block is gone too
            bool finite = true;
            double level = 0.0;
            for (int b = 0; b < 3000; ++b)
            {
                block (false);
                for (size_t i = 0; i < left.size(); ++i)
                {
                    finite = finite && std::isfinite (left[i]) && std::isfinite (right[i]);
                    level += std::abs (left[i]);
                }
            }
            expect (finite, "non-finite output after the bad block");
            expectGreaterThan (level, 1.0, "the chain went silent after the bad block");
        }

        beginTest ("a fully bypassed effect is skipped and restarts from silence when switched on");
        {
            auto delay = defaultFxSlot (FxType::Delay);
            delay.values = { 100.0f, 0.5f, 18000.0f };
            delay.mix = 0.5f;
            delay.bypassed = true;
            MixerFxStack stack ({ delay });
            stack.prepare (rate, 32);
            std::vector<float> left ((size_t) rate, 0.0f), right ((size_t) rate, 0.0f);
            left[100] = right[100] = 1.0f;   // a pick while the delay is off
            const auto run = [&] (size_t from, size_t to)
            {
                for (size_t offset = from; offset < to; offset += 32)
                {
                    float* channels[] { left.data() + offset, right.data() + offset };
                    stack.process (channels, 2, 32);
                }
            };
            run (0, 2400);   // 50 ms bypassed: the dry signal passes untouched
            expectEquals (left[100], 1.0f);
            stack.setEffectBypassed (FxType::Delay, false);
            run (2400, left.size());
            // The pick's echoes (100, 200 ... ms) would land at 4900, 9700 ...: the delay was off
            // when it was played, so none may sound.
            float echo = 0.0f;
            for (size_t i = 2400; i < left.size(); ++i)
                echo = std::max (echo, std::abs (left[i]));
            expectLessThan (echo, 1.0e-6f, "a bypassed delay replays what was played while it was off");
        }
    }
};

class SoakEngineTest : public juce::UnitTest
{
public:
    SoakEngineTest() : juce::UnitTest ("SoakEngine", "Soak") {}

    void runTest() override
    {
        constexpr double rate = 48000.0;
        const auto prog = soak::programme (rate, -62.0f, true);
        NamLibrary::instance().scan();
        const auto& clean = FxPresets::factory().front().stack;   // the maintainer's NAM Twin when present

        beginTest ("the input chain live, loops recorded through it, an instrument track's loop replaying through its FX (frozen): finite, allocation-free, load reported");
        // 32 samples here; LOOPMIND_SOAK_BLOCKS="32 64 128" measures more (the loads are logged).
        juce::Array<int> sizes { 32 };
        if (const auto env = juce::SystemStats::getEnvironmentVariable ("LOOPMIND_SOAK_BLOCKS", {}); env.isNotEmpty())
        {
            sizes.clear();
            for (const auto& token : juce::StringArray::fromTokens (env, " ,", {}))
                sizes.add (token.getIntValue());
        }
        const auto seconds = juce::SystemStats::getEnvironmentVariable ("LOOPMIND_SOAK_SECONDS", "1").getDoubleValue();
        // LOOPMIND_SOAK_TRACKS (default 4) loops: audio tracks recording the input chain, and (with
        // two or more) the last one an instrument track whose loop replays through its own FX;
        // LOOPMIND_SOAK_FREEZE=0 replays that one live (no frozen render)
        const auto loops = std::clamp (juce::SystemStats::getEnvironmentVariable ("LOOPMIND_SOAK_TRACKS", "4").getIntValue(), 1, 8);
        const auto freeze = juce::SystemStats::getEnvironmentVariable ("LOOPMIND_SOAK_FREEZE", "1") != "0";
        for (const auto block : sizes)
        {
            lmtest::Rig r (rate, 30.0, 0, loops, true, freeze);
            r.sizes = { block };
            r.source = [&prog] (int64_t clock, int channel)
            { return channel == 0 ? prog.audio[(size_t) clock % prog.audio.size()] : 0.0f; };
            r.engine->setInputChain (std::make_unique<MixerFxStack> (clean));
            const auto keys = loops >= 2 ? loops - 1 : -1;
            if (keys >= 0)
            {
                r.engine->setTrackInstrument (keys, std::make_unique<lmtest::SignalInstrument> ([&prog] (int64_t n)
                { return prog.audio[(size_t) n % prog.audio.size()]; }));
                r.engine->setTrackChain (keys, std::make_unique<MixerFxStack> (clean));
            }

            bool finite = true;
            double loadSum = 0.0;
            float loadPeak = 0.0f;
            long long blocks = 0;
            r.onBlock = [&] (int n)
            {
                for (int i = 0; i < n; ++i)
                    finite = finite && std::isfinite (r.out[0][(size_t) i]) && std::isfinite (r.out[1][(size_t) i]);
                const auto load = r.engine->takePeakLoad();
                loadSum += load;
                loadPeak = std::max (loadPeak, load);
                ++blocks;
            };
            const auto phase = [&] (const juce::String& what)
            {
                logMessage ("block " + juce::String (block) + ", " + what + ": mean load "
                            + juce::String (100.0 * loadSum / (double) std::max (1LL, blocks), 1) + "%, peak "
                            + juce::String (100.0f * loadPeak, 0) + "%");
                loadSum = 0.0;
                loadPeak = 0.0f;
                blocks = 0;
            };
            r.run ((int64_t) (seconds * rate));
            phase ("live chain only");
            for (int t = 0; t < loops; ++t)
            {
                r.cycleNow (t, 0);              // record a loop on track t
                r.run ((int64_t) (seconds * rate));
                r.cycleNow (t, 0);              // close it: it plays as recorded (the instrument's: through its replay rack)
                // let it freeze (the rig renders in service(), outside the timed callback)
                r.run ((int64_t) (0.5 * rate));
                loadSum = 0.0, loadPeak = 0.0f, blocks = 0;
                r.run ((int64_t) (2.0 * seconds * rate));
                int frozen = 0;
                for (int k = 0; k <= t; ++k)
                    frozen += r.engine->isReplayFrozen (k) ? 1 : 0;
                phase ("live + " + juce::String (t + 1) + " loops (" + juce::String (frozen) + " frozen)");
            }
            expect (finite, "non-finite engine output");
            expectEquals (r.callbackAllocations, 0LL);
            for (int t = 0; t < loops; ++t)
            {
                expect (r.state (t, 0) == ClipState::Playing, "track " + juce::String (t) + " loop is not playing");
                if (t == keys)
                    expect (! freeze || r.engine->isReplayFrozen (t), "the instrument track's loop did not freeze");
                else
                    expect (! r.engine->isReplayFrozen (t), "an audio track's loop has nothing to freeze");
            }
        }
    }
};

SoakFxTest soakFxTest;
SoakEngineTest soakEngineTest;
} // namespace
