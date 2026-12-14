#include "TestRig.h"
#include "ToneRig.h"
#include "engine/AmpCab.h"
#include "engine/CabIrLibrary.h"
#include "engine/MixerFx.h"
#include "model/FxPresets.h"
#include "model/Project.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <numeric>

namespace
{
using namespace lm;
using namespace lmtest;

std::vector<float> sine (int length, float level, double hz, double rate = 48000.0)
{
    std::vector<float> s ((size_t) length);
    for (size_t i = 0; i < s.size(); ++i)
        s[i] = level * (float) std::sin (2.0 * std::numbers::pi * hz * (double) i / rate);
    return s;
}

/** Runs a stack in 32-sample blocks on two channels; returns the allocations in process(). */
long long runStereo (MixerFxStack& stack, std::vector<float>& left, std::vector<float>& right)
{
    const auto before = allocguard::count();
    for (size_t offset = 0; offset < left.size(); offset += 32)
    {
        const auto n = (int) std::min<size_t> (32, left.size() - offset);
        float* channels[] { left.data() + offset, right.data() + offset };
        allocguard::Scope guard;
        stack.process (channels, 2, n);
    }
    return allocguard::count() - before;
}

float rmsOf (const std::vector<float>& x, size_t from = 0)
{
    double sum = 0.0;
    for (size_t i = from; i < x.size(); ++i)
        sum += (double) x[i] * x[i];
    return (float) std::sqrt (sum / (double) std::max<size_t> (1, x.size() - from));
}

double magnitudeDb (const std::vector<float>& ir, double hz, double rate)
{
    std::complex<double> h {};
    for (size_t n = 0; n < ir.size(); ++n)
        h += (double) ir[n] * std::polar (1.0, -2.0 * std::numbers::pi * hz * (double) n / rate);
    return 20.0 * std::log10 (std::abs (h) + 1.0e-12);
}

FxSlotConfig slot (FxType type, std::initializer_list<float> values, float mix)
{
    auto s = defaultFxSlot (type);
    std::copy (values.begin(), values.end(), s.values.begin());
    s.mix = mix;
    return s;
}

class ToneFxTest : public juce::UnitTest
{
public:
    ToneFxTest() : juce::UnitTest ("ToneFx", "Mixer FX") {}

    void runTest() override
    {
        beginTest ("Compressor, EQ and Room: finite, allocation-free, zero latency, mono and stereo");
        for (const auto type : { FxType::Compressor, FxType::Eq, FxType::Room })
        {
            const auto& info = fxTypeInfo (type);
            for (const auto extreme : { -1, 0, 1 })
            {
                auto config = defaultFxSlot (type);
                for (int p = 0; p < info.numParameters; ++p)
                {
                    const auto& spec = info.parameters[(size_t) p];
                    config.values[(size_t) p] = extreme < 0 ? spec.minimum : extreme > 0 ? spec.maximum : spec.initial;
                }
                MixerFxStack stack ({ config });
                stack.prepare (48000.0, 64);
                expectEquals (stack.latencySamples(), 0, info.name);
                auto left = tonerig::diGuitar (48000.0);
                left.resize (24000);
                auto right = left;
                expectEquals (runStereo (stack, left, right), 0LL, info.name);
                expect (std::all_of (left.begin(), left.end(), [] (float v) { return std::isfinite (v); }), info.name);
                expect (std::all_of (right.begin(), right.end(), [] (float v) { return std::isfinite (v); }), info.name);

                std::array<float, 256> mono {};
                mono[0] = 1.0f;
                float* channels[] { mono.data() };
                const auto before = allocguard::count();
                {
                    allocguard::Scope guard;
                    stack.process (channels, 1, 64);
                }
                expectEquals (allocguard::count() - before, 0LL);
                expect (std::all_of (mono.begin(), mono.end(), [] (float v) { return std::isfinite (v); }));
            }
        }

        beginTest ("the compressor narrows the dynamic range");
        {
            const auto level = [] (float input)
            {
                MixerFxStack stack ({ slot (FxType::Compressor, { -30.0f, 6.0f, 2.0f, 100.0f, 0.0f }, 1.0f) });
                stack.prepare (48000.0, 64);
                auto left = sine (24000, input, 220.0), right = left;
                runStereo (stack, left, right);
                return juce::Decibels::gainToDecibels (rmsOf (left, 12000));
            };
            // 20 dB more input gives far less than 20 dB more output above the threshold.
            const auto quiet = level (0.03f), loud = level (0.3f);
            expectLessThan (loud - quiet, 10.0f);
            expectGreaterThan (loud - quiet, 1.0f);
        }

        beginTest ("the EQ boosts and cuts where it is set");
        {
            const auto gainAt = [] (double hz, std::initializer_list<float> settings)
            {
                MixerFxStack stack ({ slot (FxType::Eq, settings, 1.0f) });
                stack.prepare (48000.0, 64);
                auto left = sine (9600, 0.1f, hz), right = left;
                runStereo (stack, left, right);
                return juce::Decibels::gainToDecibels (rmsOf (left, 4800) / (0.1f / std::sqrt (2.0f)));
            };
            expectWithinAbsoluteError (gainAt (1000.0, { 0.0f, 800.0f, 0.0f, 0.0f, 20.0f, 20000.0f }), 0.0f, 0.2f);
            expectGreaterThan (gainAt (800.0, { 0.0f, 800.0f, 9.0f, 0.0f, 20.0f, 20000.0f }), 8.0f);
            expectLessThan (gainAt (60.0, { 0.0f, 800.0f, 0.0f, 0.0f, 200.0f, 20000.0f }), -8.0f);
            expectGreaterThan (gainAt (8000.0, { 0.0f, 800.0f, 0.0f, 10.0f, 20.0f, 20000.0f }), 8.0f);
        }

        beginTest ("Room widens a dual-mono input and the ambience mix keeps the dry signal at unity");
        {
            MixerFxStack stack ({ slot (FxType::Room, { 0.5f, 1.0f, 6000.0f }, 0.5f) });
            stack.prepare (48000.0, 64);
            std::vector<float> left (4800, 0.0f), right (4800, 0.0f);
            left[0] = right[0] = 1.0f;
            runStereo (stack, left, right);
            expectWithinAbsoluteError (left[0], 1.0f, 1.0e-4f);
            double side = 0.0;
            for (size_t i = 1; i < left.size(); ++i)
                side += std::abs (left[i] - right[i]);
            expectGreaterThan (side, 0.1);
            expect (fxIsAmbience (FxType::Room) && fxIsAmbience (FxType::Delay) && fxIsAmbience (FxType::Reverb));
            expect (! fxIsAmbience (FxType::Chorus) && ! fxIsAmbience (FxType::Amp));
        }

        beginTest ("built-in cabinets are minimum-phase speaker responses at every rate");
        for (const auto rate : { 44100.0, 48000.0, 96000.0 })
            for (int model = 0; model < kNumBuiltInCabinets; ++model)
            {
                CabIrLibrary::instance().prepareBuiltIns (rate);
                const auto* ir = CabIrLibrary::instance().builtIn (model, rate);
                expect (ir != nullptr, kCabinetNames[model]);
                if (ir == nullptr)
                    continue;
                const auto& taps = ir->taps;
                expect (! taps.empty() && (int) taps.size() <= CabIrLibrary::kMaxTaps);
                // Minimum phase: the energy arrives at once (no pre-ringing, no latency).
                double total = 0.0, early = 0.0;
                for (size_t n = 0; n < taps.size(); ++n)
                {
                    total += (double) taps[n] * taps[n];
                    if ((double) n < rate * 0.004)
                        early += (double) taps[n] * taps[n];
                }
                expectGreaterThan (early / total, 0.8, kCabinetNames[model]);
                const auto ref = magnitudeDb (taps, 1000.0, rate);
                expectLessThan (magnitudeDb (taps, 40.0, rate), ref - 3.0, kCabinetNames[model]);   // low cut
                expectLessThan (magnitudeDb (taps, 8000.0, rate), ref - 10.0, kCabinetNames[model]); // cone roll-off
                expectLessThan (magnitudeDb (taps, 12000.0, rate), ref - 18.0, kCabinetNames[model]);
                if (model == 2 || model == 3)
                {
                    // Closed 4x12: resonance bump and presence peak.
                    expectGreaterThan (magnitudeDb (taps, 110.0, rate), ref + 1.0, kCabinetNames[model]);
                    expectGreaterThan (std::max (magnitudeDb (taps, 2000.0, rate), magnitudeDb (taps, 2600.0, rate)), ref + 1.5,
                                       kCabinetNames[model]);
                }
            }

        beginTest ("the passive tone stack: the mid knob moves the mids, the bass knob the lows");
        {
            const auto level = [] (double hz, float bass, float mid)
            {
                auto amp = defaultFxSlot (FxType::Amp);
                amp.values = { 0.0f, 0.0f, bass, mid, 5.0f, 0.0f };
                MixerFxStack stack ({ amp });
                stack.prepare (48000.0, 64);
                auto left = sine (9600, 0.01f, hz), right = left;
                runStereo (stack, left, right);
                return juce::Decibels::gainToDecibels (rmsOf (left, 4800));
            };
            expectGreaterThan (level (500.0, 5.0f, 10.0f) - level (500.0, 5.0f, 0.0f), 4.0f);
            expectGreaterThan (level (80.0, 10.0f, 5.0f) - level (80.0, 0.0f, 5.0f), 6.0f);
        }

        beginTest ("every amp voicing reports a small latency that grows with its stages");
        for (int voicing = 0; voicing < kNumAmpVoicings; ++voicing)
        {
            auto amp = defaultFxSlot (FxType::Amp);
            amp.values[AmpParam::Voicing] = (float) voicing;
            MixerFxStack stack ({ amp, defaultFxSlot (FxType::Cab), defaultFxSlot (FxType::Eq), defaultFxSlot (FxType::Room) });
            stack.prepare (48000.0, 128);
            expect (stack.latencySamples() >= 1 && stack.latencySamples() <= 4, kAmpVoicingNames[voicing]);
        }

        beginTest ("new effects round-trip through the project JSON; old JSON without them still loads");
        {
            const FxStackConfig stack { slot (FxType::Compressor, { -18.0f, 3.0f, 5.0f, 90.0f, 2.0f }, 1.0f),
                                        slot (FxType::Eq, { 2.0f, 900.0f, -3.0f, 1.0f, 80.0f, 9000.0f }, 1.0f),
                                        slot (FxType::Room, { 0.3f, 0.7f, 4000.0f }, 0.2f) };
            const auto loaded = ProjectIO::fxStackFromJson (juce::JSON::parse (juce::JSON::toString (ProjectIO::fxStackToJson (stack))));
            expect (loaded == stack);

            const auto old = ProjectIO::fxStackFromJson (juce::JSON::parse (
                R"([ { "type": "amp", "values": [ 1.0, 5.0, 5.0, 5.0, 5.0, 0.0 ] },
                     { "type": "cab", "values": [ 2.0, 60.0, 12000.0, 0.0 ] },
                     { "type": "reverb", "mix": 0.2, "values": [ 0.5, 0.5, 1.0 ] } ])"));
            expectEquals ((int) old.size(), 3);
            if (old.size() == 3)
            {
                expect (old[0].type == FxType::Amp && old[1].type == FxType::Cab && old[2].type == FxType::Reverb);
                expectWithinAbsoluteError (old[2].mix, 0.2f, 1.0e-6f);
            }
        }

        beginTest ("a mono input is monitored in stereo through the input chain, allocation-free");
        {
            Rig r;
            r.source = [] (int64_t clock, int channel)
            { return channel == 0 ? 0.3f * (float) std::sin ((double) clock * 0.05) : 0.0f; };
            r.sizes = { 32 };
            r.engine->setInputChain (std::make_unique<MixerFxStack> (
                FxStackConfig { defaultFxSlot (FxType::Amp), defaultFxSlot (FxType::Cab),
                                slot (FxType::Room, { 0.5f, 1.0f, 6000.0f }, 0.5f) }));
            r.run (48000 / 4);
            expectEquals (r.callbackAllocations, 0LL);
            double side = 0.0, level = 0.0;
            for (int i = 0; i < 32; ++i)
            {
                side += std::abs (r.out[0][(size_t) i] - r.out[1][(size_t) i]);
                level += std::abs (r.out[0][(size_t) i]);
            }
            expectGreaterThan (level, 0.01);
            expectGreaterThan (side, 1.0e-4);
        }
    }
};

class PresetToneTest : public juce::UnitTest
{
public:
    PresetToneTest() : juce::UnitTest ("PresetTone", "LoopMind") {}

    void runTest() override
    {
        constexpr double rate = 48000.0;
        // Runs with whatever Documents/LoopMind holds (the maintainer's NAM Twin and Mesa IR for Clean, or
        // the native fallback); both paths are matched.
        beginTest ("factory presets sit near -14 LUFS short-term, perceptually matched, true peak below -1 dBTP");
        {
            const auto di = tonerig::diGuitar (rate);
            const auto dry = tonerig::analyse ({ di, di }, rate);
            std::vector<double> perceived;
            for (const auto& preset : FxPresets::factory())
            {
                const auto result = tonerig::render (preset.stack, di, rate, 128, true);
                const auto m = tonerig::analyse (result.audio, rate);
                const auto p = tonerig::perceivedLoudness (m);
                logMessage (preset.name + ": S90 " + juce::String (m.shortTerm, 1) + " LUFS, perceived " + juce::String (p, 1)
                            + ", " + juce::String (m.lufs, 1) + " LUFS integrated, " + juce::String (m.truePeakDb, 1)
                            + " dBTP, crest " + juce::String (m.crestDb, 1) + " dB, side " + juce::String (m.sideDb, 1)
                            + " dB, mono " + juce::String (m.monoLossDb, 2) + " dB, 80-250 " + juce::String (m.low, 1)
                            + ", 2.5-5k " + juce::String (m.presence, 1) + ", >6k " + juce::String (m.fizz, 1));
                expect (std::isfinite (m.lufs) && std::isfinite (m.shortTerm), preset.name);
                perceived.push_back (p);
                expectGreaterThan (m.lufs, dry.lufs + 6.0, preset.name + " is not much louder than the dry DI");
                expectWithinAbsoluteError (m.shortTerm, -14.0, 1.5, preset.name + " short-term loudness");
                expectLessThan (m.truePeakDb, -1.0, preset.name + " true peak");
                expectLessThan (m.crestDb, 17.0, preset.name + " is too spiky (needs compression)");
                // Width without losing the mono sum.
                expectGreaterThan (m.monoLossDb, -1.5, preset.name + " collapses in mono");

                bool hasCab = false, drives = false, dualCab = false;
                for (const auto& s : preset.stack)
                {
                    if (s.bypassed)
                        continue;   // the chain's switched-off slots
                    hasCab |= s.type == FxType::Cab;
                    dualCab |= s.type == FxType::Cab && s.values[CabParam::Stereo] > 0.0f;
                    drives |= s.type == FxType::Amp && (int) std::lround (s.values[AmpParam::Voicing]) >= 2
                              && (int) std::lround (s.values[AmpParam::Voicing]) < kNamVoicing;
                }
                if (hasCab)
                {
                    expectLessThan (m.fizz, -27.0, preset.name + " is fizzy above 6 kHz");
                    expectLessThan (m.sideDb, -3.0, preset.name + " is wider than it is deep");
                }
                if (dualCab)
                    expectGreaterThan (m.sideDb, -16.0, preset.name + " is still mono");
                if (drives)
                    expectGreaterThan (std::max (m.low, m.lowMid), -6.0, preset.name + " lacks body");
            }
            const auto [lowest, highest] = std::minmax_element (perceived.begin(), perceived.end());
            expectLessThan (*highest - *lowest, 2.0, "factory preset perceived loudness spread");
        }

        beginTest ("Clean, Crunch and Ambient stay within 2 dB of Lead (perceived) for a DI peaking at -6, -12 and -18 dBFS");
        {
            const auto& presets = FxPresets::factory();
            const auto find = [&] (const juce::String& wanted) -> const FxPreset&
            {
                return *std::find_if (presets.begin(), presets.end(), [&] (const FxPreset& p) { return p.name == wanted; });
            };
            for (const auto inputDb : { -6.0f, -12.0f, -18.0f })
            {
                const auto di = tonerig::diGuitar (rate, inputDb);
                const auto level = [&] (const juce::String& presetName)
                { return tonerig::perceivedLoudness (tonerig::analyse (tonerig::render (find (presetName).stack, di, rate, 128, true).audio, rate)); };
                const auto lead = level ("Lead");
                for (const auto* presetLabel : { "Clean", "Crunch", "Ambient" })
                {
                    const auto clean = level (presetLabel);
                    logMessage (juce::String (presetLabel) + " at " + juce::String (inputDb, 0) + " dBFS in: " + juce::String (clean, 1)
                                + " vs Lead " + juce::String (lead, 1));
                    expectWithinAbsoluteError (clean, lead, 2.0, juce::String (presetLabel) + " vs Lead at " + juce::String (inputDb, 0));
                }
            }
        }
    }
};

/** The level measure CabIrLibrary normalises to: mean magnitude over 150 Hz-3 kHz. */
double bandLevel (const std::vector<float>& taps, double rate)
{
    constexpr int points = 16;
    double sum = 0.0;
    for (int p = 0; p < points; ++p)
    {
        const auto hz = 150.0 * std::pow (3000.0 / 150.0, (double) p / (points - 1));
        sum += std::pow (10.0, magnitudeDb (taps, hz, rate) / 20.0);
    }
    return sum / points;
}

class AkCabTest : public juce::UnitTest
{
public:
    AkCabTest() : juce::UnitTest ("AkCabs", "Mixer FX") {}

    void runTest() override
    {
        beginTest ("every bundled AK-SPKRS IR loads: finite, <= 2048 taps, no pre-delay, normalised, at every rate");
        for (const auto rate : { 44100.0, 48000.0, 96000.0 })
        {
            CabIrLibrary::instance().prepareBuiltIns (rate);
            for (int cabinet = kFirstAkCabinet; cabinet < kNumCabinetChoices; ++cabinet)
            {
                const juce::String cabName (kCabinetNames[cabinet]);
                const auto* ir = CabIrLibrary::instance().builtIn (cabinet, rate);
                expect (ir != nullptr, cabName + " is not embedded");
                if (ir == nullptr)
                    continue;
                const auto& taps = ir->taps;
                expect (! taps.empty() && (int) taps.size() <= CabIrLibrary::kMaxTaps, cabName);
                expect (std::all_of (taps.begin(), taps.end(), [] (float v) { return std::isfinite (v); }), cabName);
                // The pre-delay is trimmed: the response starts at once and peaks early.
                size_t peakAt = 0;
                for (size_t n = 0; n < taps.size(); ++n)
                    if (std::abs (taps[n]) > std::abs (taps[peakAt]))
                        peakAt = n;
                const auto onset = (size_t) (std::find_if (taps.begin(), taps.end(), [&] (float v)
                                             { return std::abs (v) >= 0.05f * std::abs (taps[peakAt]); }) - taps.begin());
                expectLessThan ((double) onset, rate * 0.0003, cabName + " starts late");
                expectLessThan ((double) peakAt, rate * 0.003, cabName + " peaks late");
                // Levelled like the designed cabinets and user IRs.
                expectWithinAbsoluteError (bandLevel (taps, rate), 1.0, 0.01);
                // The guitar speaker band dominates; the top is rolled off (no fizz).
                expectLessThan (magnitudeDb (taps, 10000.0, rate), 20.0 * std::log10 (bandLevel (taps, rate)) - 10.0, cabName);
            }
        }

        beginTest ("AK cabinets add no latency, run allocation-free and switch with a crossfade");
        for (int cabinet = kFirstAkCabinet; cabinet < kNumCabinetChoices; ++cabinet)
        {
            const juce::String cabName (kCabinetNames[cabinet]);
            auto cab = defaultFxSlot (FxType::Cab);
            cab.values = { (float) cabinet, 20.0f, 20000.0f, 0.0f };
            MixerFxStack stack ({ cab });
            stack.prepare (48000.0, 64);
            expectEquals (stack.latencySamples(), 0, cabName);
            // The impulse response comes out unchanged and undelayed: it is the FIR itself.
            std::vector<float> left (4096, 0.0f);
            left[0] = 1.0f;
            auto right = left;
            expectEquals (runStereo (stack, left, right), 0LL, cabName);
            const auto* ir = CabIrLibrary::instance().builtIn (cabinet, 48000.0);
            if (ir != nullptr)
                for (size_t n = 0; n < 8; ++n)
                    expectWithinAbsoluteError (left[n], ir->taps[n], 1.0e-5f, cabName);

            CabSim sim;
            sim.prepare (48000.0, 32);
            sim.setParameters (2, 0, 20.0f, 20000.0f, true);
            auto signal = tonerig::diGuitar (48000.0);
            signal.resize (9600);
            auto other = signal;
            const auto before = allocguard::count();
            for (size_t offset = 0; offset < signal.size(); offset += 32)
            {
                allocguard::Scope guard;
                if (offset == 3200)
                    sim.setParameters (cabinet, 0, 20.0f, 20000.0f);   // procedural -> AK
                if (offset == 6400)
                    sim.setParameters (3, 0, 20.0f, 20000.0f);         // AK -> procedural
                float* channels[] { signal.data() + offset, other.data() + offset };
                sim.process (channels, 2, 32);
            }
            expectEquals (allocguard::count() - before, 0LL, cabName);
            expect (std::all_of (signal.begin(), signal.end(), [] (float v) { return std::isfinite (v) && std::abs (v) < 8.0f; }), cabName);
            expect (! sim.usingFallback());
        }

        beginTest ("presets that use AK cabinets round-trip through preset and project files");
        {
            int akPresets = 0;
            for (const auto& preset : FxPresets::factory())
            {
                const bool usesAk = std::any_of (preset.stack.begin(), preset.stack.end(), [] (const FxSlotConfig& s)
                    { return ! s.bypassed && s.type == FxType::Cab && isAkCabinet ((int) std::lround (s.values[CabParam::Cabinet])); });
                if (! usesAk)
                    continue;
                ++akPresets;
                const auto again = FxPresets::fromJson (juce::JSON::parse (juce::JSON::toString (FxPresets::toJson (preset.name, preset.stack))));
                expect (again.has_value() && again->stack == preset.stack, preset.name);

                const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                        .getChildFile ("LoopMindAkCab_" + juce::Uuid().toString());
                juce::String error;
                {
                    Rig r;
                    ProjectInfo info;
                    info.inputFx = preset.stack;
                    info.applyFxStack (*r.engine, MixerStripKind::Input, 0);
                    expect (ProjectIO::save (*r.engine, info, folder, error), error);
                }
                Rig r;
                ProjectInfo loaded;
                expect (ProjectIO::load (*r.engine, loaded, folder, error), error);
                expect (loaded.inputFx == preset.stack, preset.name);
                r.run (256);
                expectEquals (r.callbackAllocations, 0LL);
                folder.deleteRecursively();
            }
            expectGreaterOrEqual (akPresets, 2);   // Crunch and Lead (Clean and Ambient: Mesa IR, designed cabs)
        }

        beginTest ("a project using the designed cabinets still loads them; a second cab is reported");
        {
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getChildFile ("LoopMindOldCab_" + juce::Uuid().toString());
            folder.createDirectory();
            const auto json = R"({
                "format": "LoopMind", "version": 1, "sampleRate": 48000.0,
                "numTracks": 1, "numScenes": 4, "bpm": 100.0, "mode": "free",
                "tracks": [ { "name": "Gtr", "inputChannel": 0,
                    "fx": [ { "type": "amp", "values": [ 1.0, 5.5, 4.5, 6.0, 6.5, -1.6 ] },
                            { "type": "cab", "values": [ 3.0, 75.0, 11000.0, 0.0 ] },
                            { "type": "cab", "values": [ 6.0, 60.0, 12000.0, 4242.0 ] } ] } ],
                "clips": []
            })";
            expect (folder.getChildFile (ProjectIO::kProjectFileName).replaceWithText (json));
            Rig r;
            ProjectInfo info;
            juce::String error;
            expect (ProjectIO::load (*r.engine, info, folder, error), error);
            // a LoopMind 4 track: its chain becomes the input chain, mapped onto the fixed slots: the first cab takes the Cab slot unchanged; the chain
            // has one Cab, so the second is left out and reported
            expect (isTrackChain (info.inputFx));
            if (isTrackChain (info.inputFx))
            {
                expectEquals (info.inputFx[TrackSlot::Cab].values[CabParam::Cabinet], 3.0f);
                expectEquals (info.inputFx[TrackSlot::Amp].values[AmpParam::Master], -1.6f);
            }
            expect (info.fxNotes.size() == 1 && info.fxNotes[0].contains ("Cab 2"), info.fxNotes.joinIntoString (";"));
            r.run (256);
            expectEquals (r.callbackAllocations, 0LL);
            folder.deleteRecursively();
        }
    }
};

class ToneDspTest : public juce::UnitTest
{
public:
    ToneDspTest() : juce::UnitTest ("ToneDsp", "Mixer FX") {}

    void runTest() override
    {
        constexpr double rate = 48000.0;

        beginTest ("every amp voicing (NAM included) is finite, allocation-free and small-latency at 32-sample blocks");
        for (int voicing = 0; voicing < kNumAmpVoicings; ++voicing)
        {
            auto amp = defaultFxSlot (FxType::Amp);
            amp.values[AmpParam::Voicing] = (float) voicing;
            amp.values[AmpParam::Gain] = 10.0f;
            MixerFxStack stack ({ amp, defaultFxSlot (FxType::Cab) });
            stack.prepare (rate, 32);
            expect (stack.latencySamples() <= 4, kAmpVoicingNames[voicing]);
            auto left = tonerig::diGuitar (rate, -6.0f);
            left.resize (48000);
            auto right = left;
            expectEquals (runStereo (stack, left, right), 0LL, kAmpVoicingNames[voicing]);
            expect (std::all_of (left.begin(), left.end(), [] (float v) { return std::isfinite (v) && std::abs (v) < 4.0f; }),
                    kAmpVoicingNames[voicing]);
        }

        beginTest ("the amp is mono: both outputs carry the same signal");
        {
            MixerFxStack stack ({ defaultFxSlot (FxType::Amp) });
            stack.prepare (rate, 32);
            auto left = sine (9600, 0.2f, 220.0), right = sine (9600, 0.1f, 330.0);
            runStereo (stack, left, right);
            expect (std::equal (left.begin(), left.end(), right.begin()));
        }

        beginTest ("the input leveller lifts a quiet guitar and trims a hot one (clean voicing)");
        {
            const auto trimFor = [&] (float peakDb)
            {
                AmpSim sim;
                sim.prepare (rate, 32);
                sim.setParameters (0, 5.0f, 5.0f, 5.0f, 5.0f, 0.0f, true);
                auto input = tonerig::diGuitar (rate, peakDb);
                input.resize ((size_t) rate * 6);
                for (size_t offset = 0; offset + 32 <= input.size(); offset += 32)
                {
                    float* channels[] { input.data() + offset };
                    sim.process (channels, 1, 32);
                }
                return sim.levellerDb();
            };
            const auto hot = trimFor (-6.0f), reference = trimFor (-8.0f), quiet = trimFor (-18.0f);
            logMessage ("leveller: -6 dBFS " + juce::String (hot, 1) + " dB, -8 " + juce::String (reference, 1) + ", -18 "
                        + juce::String (quiet, 1));
            expectWithinAbsoluteError (reference, 0.0f, 1.5f);
            expectLessThan (hot, reference);
            expectGreaterThan (quiet - reference, 7.0f);
            expectLessThan (quiet, 18.01f);
        }

        beginTest ("a NAM voicing without its model plays the native Clean voicing");
        {
            AmpSim fallback, clean;
            for (auto* sim : { &fallback, &clean })
                sim->prepare (rate, 32);
            fallback.setParameters (kNamVoicing, 5.0f, 5.0f, 5.0f, 5.0f, 0.0f, true, 0x00abcdefu);
            clean.setParameters (0, 5.0f, 5.0f, 5.0f, 5.0f, 0.0f, true);
            expect (fallback.usingFallback());
            expect (! clean.usingFallback());
            auto a = sine (4800, 0.2f, 220.0), b = a;
            for (int offset = 0; offset < 4800; offset += 32)
            {
                float* pa[] { a.data() + offset };
                float* pb[] { b.data() + offset };
                fallback.process (pa, 1, 32);
                clean.process (pb, 1, 32);
            }
            expectGreaterThan (rmsOf (a, 2400), 0.001f);
            expectWithinAbsoluteError (rmsOf (a, 2400), rmsOf (b, 2400), 0.1f * rmsOf (b, 2400));
        }

        beginTest ("the dual cabinet widens with a mono sum equal to the main cabinet");
        {
            const auto run = [&] (float stereo)
            {
                auto cab = defaultFxSlot (FxType::Cab);
                cab.values = { (float) (kFirstAkCabinet + 4), 20.0f, 20000.0f, 0.0f, (float) (kFirstAkCabinet + 1), stereo };
                MixerFxStack stack ({ cab });
                stack.prepare (rate, 32);
                tonerig::Stereo out { tonerig::diGuitar (rate), {} };
                out.left.resize (24000);
                out.right = out.left;
                expectEquals (runStereo (stack, out.left, out.right), 0LL);
                return out;
            };
            const auto mono = run (0.0f), wide = run (0.7f);
            double side = 0.0, error = 0.0, level = 0.0;
            for (size_t i = 0; i < mono.size(); ++i)
            {
                side += std::pow (wide.left[i] - wide.right[i], 2.0);
                error += std::pow (0.5 * (wide.left[i] + wide.right[i]) - mono.left[i], 2.0);
                level += std::pow (mono.left[i], 2.0);
            }
            expectGreaterThan (side / level, 0.01);
            expectLessThan (error / level, 1.0e-8);
            expect (std::equal (mono.left.begin(), mono.left.end(), mono.right.begin()));
        }

        beginTest ("the Tube Screamer drive humps the mids, clips softly and adds no latency");
        {
            const auto gainAt = [&] (double hz, float driveDb, float level)
            {
                MixerFxStack stack ({ slot (FxType::Drive, { driveDb, 16000.0f, 0.0f }, 1.0f) });
                stack.prepare (rate, 32);
                expectEquals (stack.latencySamples(), 0);
                auto left = sine (9600, level, hz), right = left;
                expectEquals (runStereo (stack, left, right), 0LL);
                expect (std::all_of (left.begin(), left.end(), [] (float v) { return std::isfinite (v); }));
                return juce::Decibels::gainToDecibels (rmsOf (left, 4800) / (level / std::sqrt (2.0f)));
            };
            // Small signal: lows pass near unity, mids get the op-amp gain.
            expectGreaterThan (gainAt (1500.0, 0.0f, 0.001f) - gainAt (80.0, 0.0f, 0.001f), 10.0f);
            // Large signal: the mid gain is clipped (output grows far less than the input).
            expectLessThan (gainAt (1000.0, 18.0f, 0.3f), gainAt (1000.0, 18.0f, 0.003f) - 15.0f);
        }

        beginTest ("the compressor's ceiling keeps samples below -1 dBFS");
        {
            MixerFxStack stack ({ slot (FxType::Compressor, { -10.0f, 2.0f, 50.0f, 100.0f, 24.0f }, 1.0f) });
            stack.prepare (rate, 32);
            auto left = sine (9600, 0.9f, 220.0), right = left;
            runStereo (stack, left, right);
            const auto peak = std::accumulate (left.begin(), left.end(), 0.0f, [] (float m, float v) { return std::max (m, std::abs (v)); });
            expectLessThan (peak, 0.892f);
        }
    }
};

ToneFxTest toneFxTest;
ToneDspTest toneDspTest;
PresetToneTest presetToneTest;
AkCabTest akCabTest;
} // namespace
