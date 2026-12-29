#include "TestRig.h"
#include "engine/AmpCab.h"
#include "engine/CabIrLibrary.h"
#include "engine/MixerFx.h"
#include "model/Project.h"

#include <cmath>
#include <complex>
#include <numbers>

namespace
{
using namespace lm;
using namespace lmtest;

/** A plucked-string-like DI signal: decaying harmonics of 110 Hz, peaks around 0.4. */
std::vector<float> diGuitar (int length, double rate = 48000.0)
{
    std::vector<float> signal ((size_t) length);
    for (int i = 0; i < length; ++i)
    {
        const auto t = (double) i / rate;
        double sample = 0.0;
        for (int h = 1; h <= 8; ++h)
            sample += std::sin (2.0 * std::numbers::pi * 110.0 * h * t) / h;
        signal[(size_t) i] = (float) (0.25 * sample * std::exp (-t * 1.5));
    }
    return signal;
}

/** Runs the processor in 32-sample blocks, like the reference ASIO buffer. Returns allocations. */
long long run (InputProcessor& fx, std::vector<float>& left, std::vector<float>* right = nullptr)
{
    const auto before = allocguard::count();
    for (size_t offset = 0; offset < left.size(); offset += 32)
    {
        const auto n = (int) std::min<size_t> (32, left.size() - offset);
        float* channels[] { left.data() + offset, right != nullptr ? right->data() + offset : nullptr };
        allocguard::Scope guard;
        fx.process (channels, right != nullptr ? 2 : 1, n);
    }
    return allocguard::count() - before;
}

bool finite (const std::vector<float>& samples)
{
    return std::all_of (samples.begin(), samples.end(), [] (float v) { return std::isfinite (v); });
}

float rms (const std::vector<float>& samples)
{
    double sum = 0.0;
    for (const auto v : samples)
        sum += (double) v * v;
    return (float) std::sqrt (sum / (double) std::max<size_t> (1, samples.size()));
}

FxSlotConfig ampSlot (int voicing, float gain)
{
    auto slot = defaultFxSlot (FxType::Amp);
    slot.values[AmpParam::Voicing] = (float) voicing;
    slot.values[AmpParam::Gain] = gain;
    return slot;
}

FxSlotConfig cabSlot (int cabinet, uint32_t ir = 0)
{
    auto slot = defaultFxSlot (FxType::Cab);
    slot.values[CabParam::Cabinet] = (float) cabinet;
    slot.values[CabParam::LowCut] = 20.0f;
    slot.values[CabParam::HighCut] = 20000.0f;
    slot.values[CabParam::UserIr] = (float) ir;
    return slot;
}

class AmpCabTest : public juce::UnitTest
{
public:
    AmpCabTest() : juce::UnitTest ("AmpCab", "Mixer FX") {}

    void runTest() override
    {
        const auto irFolder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                  .getChildFile ("LoopMindIRs_" + juce::Uuid().toString());
        CabIrLibrary::instance().setFolder (irFolder);

        beginTest ("every amp voicing gives finite, audible, bounded output with no allocation");
        for (int voicing = 0; voicing < kNumAmpVoicings; ++voicing)
            for (const auto gain : { 0.0f, 5.0f, 10.0f })
            {
                MixerFxStack stack ({ ampSlot (voicing, gain), cabSlot (2) });
                stack.prepare (48000.0, 512);
                auto left = diGuitar (24000), right = left;
                expectEquals (run (stack, left, &right), 0LL);
                expect (finite (left) && finite (right));
                const auto level = rms (left);
                expectGreaterThan (level, 0.005f, kAmpVoicingNames[voicing]);
                expectLessThan (level, 1.0f, kAmpVoicingNames[voicing]);
                logMessage (juce::String (kAmpVoicingNames[voicing]) + " gain " + juce::String (gain, 0) + ": "
                            + juce::String (juce::Decibels::gainToDecibels (level), 1) + " dBFS RMS");
                // The oversampler's IIR group delay is a few samples and is reported.
                expect (stack.latencySamples() >= 0 && stack.latencySamples() <= 4);
            }

        beginTest ("higher gain adds harmonics (the amp distorts)");
        {
            const auto crest = [] (int voicing, float gain)
            {
                MixerFxStack stack ({ ampSlot (voicing, gain) });
                stack.prepare (48000.0, 512);
                std::vector<float> sine (9600);
                for (size_t i = 0; i < sine.size(); ++i)
                    sine[i] = 0.3f * (float) std::sin (2.0 * std::numbers::pi * 220.0 * (double) i / 48000.0);
                run (stack, sine);
                const std::vector<float> tail (sine.begin() + 4800, sine.end());
                float peak = 0.0f;
                for (const auto v : tail)
                    peak = std::max (peak, std::abs (v));
                return peak / std::max (1.0e-6f, rms (tail));
            };
            // A clean sine has a crest factor of 1.414; clipping flattens it towards 1.
            expectLessThan (crest (2, 10.0f), crest (0, 0.0f) - 0.1f);
        }

        beginTest ("built-in cabinets add zero latency and shape the response");
        for (int cabinet = 0; cabinet < kNumBuiltInCabinets; ++cabinet)
        {
            MixerFxStack stack ({ cabSlot (cabinet) });
            stack.prepare (48000.0, 512);
            expectEquals (stack.latencySamples(), 0);
            std::vector<float> impulse (4800, 0.0f);
            impulse[0] = 1.0f;
            expectEquals (run (stack, impulse), 0LL);
            expect (finite (impulse));
            expect (std::abs (impulse[0]) > 1.0e-4f, "the response starts at the impulse");

            // A guitar speaker rolls off steeply: 10 kHz well below 1 kHz.
            const auto band = [&impulse] (double hz)
            {
                std::complex<double> h {};
                for (size_t n = 0; n < impulse.size(); ++n)
                    h += (double) impulse[n] * std::polar (1.0, -2.0 * std::numbers::pi * hz * (double) n / 48000.0);
                return std::abs (h);
            };
            expectLessThan (band (10000.0), band (1000.0) * 0.25, kCabinetNames[cabinet]);
        }

        beginTest ("a user IR convolves with zero latency and allocation-free switching");
        {
            std::vector<float> response (600);
            for (size_t i = 0; i < response.size(); ++i)
                response[i] = (float) (std::exp (-(double) i / 60.0) * std::cos ((double) i * 0.3));
            const auto id = CabIrLibrary::instance().registerImpulse ("test cab.wav", response.data(),
                                                                       (int) response.size(), 44100.0);
            expect (id != 0);

            MixerFxStack stack ({ cabSlot (kUserIrCabinet, id) });
            stack.prepare (48000.0, 512);
            expectEquals (stack.latencySamples(), 0);
            const auto* ir = CabIrLibrary::instance().find (id, 48000.0);
            expect (ir != nullptr && ! ir->taps.empty() && (int) ir->taps.size() <= CabIrLibrary::kMaxTaps);

            std::vector<float> impulse (2048, 0.0f);
            impulse[0] = 1.0f;
            expectEquals (run (stack, impulse), 0LL);
            if (ir != nullptr)
                for (size_t i = 0; i < 64; ++i)
                    expectWithinAbsoluteError (impulse[i], ir->taps[i], 1.0e-5f);

            // A device restart re-prepares the stack with the user IR selected.
            stack.prepare (48000.0, 256);
            std::fill (impulse.begin(), impulse.end(), 0.0f);
            impulse[0] = 1.0f;
            expectEquals (run (stack, impulse), 0LL);
            if (ir != nullptr)
                expectWithinAbsoluteError (impulse[0], ir->taps[0], 1.0e-5f);

            // Switch to a built-in model and back while running: crossfades, no allocation.
            auto config = stack.readSlot (0).value();
            config.values[CabParam::Cabinet] = 0.0f;
            {
                allocguard::Scope guard;
                const auto before = allocguard::count();
                expect (stack.updateSlot (0, config));
                expectEquals (allocguard::count() - before, 0LL);
            }
            auto signal = diGuitar (4800);
            expectEquals (run (stack, signal), 0LL);
            expect (finite (signal));
        }

        beginTest ("a missing user IR falls back to a built-in cabinet");
        {
            MixerFxStack stack ({ cabSlot (kUserIrCabinet, 12345) });
            stack.prepare (48000.0, 512);
            auto signal = diGuitar (4800);
            expectEquals (run (stack, signal), 0LL);
            expect (finite (signal));
            expectGreaterThan (rms (signal), 0.001f);
        }

        beginTest ("IR files are imported into the IR folder and loaded off the audio thread");
        {
            const auto source = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getChildFile ("LoopMindIrSource_" + juce::Uuid().toString() + ".wav");
            std::vector<float> response (3000, 0.0f);
            response[0] = 0.7f;
            response[10] = -0.3f;
            response[2999] = 0.0001f;
            const float* data[] { response.data() };
            juce::String error;
            expect (ProjectIO::writeWav (source, data, 1, (int64_t) response.size(), 96000.0, error), error);
            CabIrLibrary::instance().prepareRate (48000.0);
            const auto id = CabIrLibrary::instance().import (source, error);
            expect (id != 0, error);
            expect (irFolder.getChildFile (source.getFileName()).existsAsFile());
            expectEquals (CabIrLibrary::instance().nameFor (id), source.getFileName());
            const auto* ir = CabIrLibrary::instance().find (id, 48000.0);
            expect (ir != nullptr);
            if (ir != nullptr)
                expect ((int) ir->taps.size() <= CabIrLibrary::kMaxTaps);
            source.deleteFile();
        }

        beginTest ("amp and cab states played over a loop switch on the audio thread without allocating");
        {
            MixerFxPlayback playback;
            playback.prepare (48000.0, 512);
            FxState state;
            state.count = 2;
            state.slots[0] = ampSlot (1, 6.0f);
            state.slots[1] = cabSlot (3);
            {
                allocguard::Scope guard;
                const auto before = allocguard::count();
                playback.setState (state);
                state.slots[0].values[AmpParam::Voicing] = 3.0f;
                state.slots[1].values[CabParam::Cabinet] = 5.0f;
                playback.setState (state);
                expectEquals (allocguard::count() - before, 0LL);
            }
            auto signal = diGuitar (4800);
            expectEquals (run (playback, signal), 0LL);
            expect (finite (signal));
            expectGreaterThan (rms (signal), 0.001f);
        }

        beginTest ("an amp and cab input chain runs in the engine callback without allocating");
        {
            Rig r;
            r.source = [] (int64_t clock, int) { return 0.3f * (float) std::sin ((double) clock * 0.05); };
            r.sizes = { 32 };
            r.engine->setInputChain (std::make_unique<MixerFxStack> (
                FxStackConfig { ampSlot (2, 7.0f), cabSlot (2), defaultFxSlot (FxType::Reverb) }));
            r.run (48000 / 4);
            expectEquals (r.callbackAllocations, 0LL);
            expect (std::all_of (r.out[0].begin(), r.out[0].begin() + 32, [] (float v) { return std::isfinite (v); }));
        }

        irFolder.deleteRecursively();
    }
};

AmpCabTest ampCabTest;
} // namespace
