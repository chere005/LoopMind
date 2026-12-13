// The amp's input gate (AmpSim::setGate, AmpParam::Gate): a downward expander over the input's
// measured noise floor, keyed by the guitar before the volume pedal. A ringing note must keep its
// tail (the gated render matches the ungated one until the note sinks into the floor), a half-down
// volume pedal must not make it close sooner, hum-only gaps must still be turned down, and the
// parameter must survive save/load (projects without it get the default).

#include "SoakRig.h"
#include "TestRig.h"
#include "engine/NamModel.h"
#include "engine/VolumeLaw.h"
#include "model/FxPresets.h"
#include "model/Project.h"

#include <juce_core/juce_core.h>

namespace
{
using namespace lm;

constexpr double kRate = 48000.0;
constexpr size_t kWindow = 2400;   // 50 ms

std::vector<double> windowsDb (const std::vector<float>& x)
{
    std::vector<double> out;
    for (size_t w = 0; w + kWindow <= x.size(); w += kWindow)
    {
        double sum = 0.0;
        for (size_t i = w; i < w + kWindow; ++i)
            sum += (double) x[i] * x[i];
        out.push_back (10.0 * std::log10 (std::max (1.0e-20, sum / (double) kWindow)));
    }
    return out;
}

FxStackConfig withGate (FxStackConfig stack, float amount)
{
    for (auto& slot : stack)
        if (slot.type == FxType::Amp)
            slot.values[AmpParam::Gate] = amount;
    return stack;
}

double floorRmsDb (double rate, float floorDb, size_t length)
{
    std::vector<float> floor (length, 0.0f);
    soak::addNoiseFloor (floor, rate, floorDb);
    double sum = 0.0;
    for (const auto v : floor)
        sum += (double) v * v;
    return 10.0 * std::log10 (sum / (double) length);
}

/** A live-chain stand-in that records what the engine hands it: the input and the gate key. */
struct KeyProbe final : InputProcessor
{
    void prepare (double, int) override {}
    int latencySamples() const noexcept override { return 0; }
    void setGateKey (const float* k) noexcept override { key = k; }
    void process (float* const* channels, int, int numSamples) noexcept override
    {
        for (int i = 0; i < numSamples; ++i)
        {
            inputPeak = std::max (inputPeak, std::abs (channels[0][i]));
            if (key != nullptr)
                keyPeak = std::max (keyPeak, key[i]);
        }
        keyed = keyed || key != nullptr;
        key = nullptr;
    }
    const float* key = nullptr;
    float inputPeak = 0.0f, keyPeak = 0.0f;
    bool keyed = false;
};

class AmpGateTest : public juce::UnitTest
{
public:
    AmpGateTest() : juce::UnitTest ("AmpGate", "Mixer FX") {}

    void runTest() override
    {
        NamLibrary::instance().scan();
        const auto& presets = FxPresets::factory();

        beginTest ("a long ringing note keeps its tail in every factory preset (gate on = gate off until the floor)");
        for (const auto floorDb : { -90.0f, -62.0f })
            for (const auto peakDb : { -18.0f, -24.0f })
            {
                const auto note = soak::sustainedNote (kRate, 14.0, peakDb);
                auto input = note;
                soak::addNoiseFloor (input, kRate, floorDb);
                const auto noteDb = windowsDb (note);
                const auto floor = floorRmsDb (kRate, floorDb, note.size());
                for (const auto& preset : presets)
                {
                    const auto on = windowsDb (soak::renderWithPedal (withGate (preset.stack, 5.0f), input, kRate, 32, 1.0f));
                    const auto off = windowsDb (soak::renderWithPedal (withGate (preset.stack, 0.0f), input, kRate, 32, 1.0f));
                    double worst = 0.0, until = 0.0;
                    for (size_t w = (size_t) ((soak::kNoteStart + 0.3) * kRate) / kWindow; w < on.size(); ++w)
                    {
                        if (noteDb[w] < floor + 10.0)
                            break;   // the tail is in the noise floor
                        worst = std::max (worst, std::abs (on[w] - off[w]));
                        until = (double) (w * kWindow) / kRate - soak::kNoteStart;
                    }
                    logMessage (preset.name + ", DI peak " + juce::String (peakDb, 0) + " dBFS, floor " + juce::String (floorDb, 0)
                                + ": gated within " + juce::String (worst, 2) + " dB of ungated for " + juce::String (until, 1) + " s");
                    expectLessThan (worst, 1.0, preset.name + ": the gate changes a ringing note (DI peak " + juce::String (peakDb, 0) + ")");
                    expectGreaterThan (until, 3.0, "the note rang too briefly to test");
                }
            }

        beginTest ("a volume pedal at 60 % does not change when the gate closes (keyed before the pedal)");
        {
            // Over the soak hum the gate does act at the very end of the tail: the same place at any pedal.
            auto input = soak::sustainedNote (kRate, 14.0, -18.0f);
            soak::addNoiseFloor (input, kRate, -62.0f);
            const auto crunch = withGate (presets[1].stack, 5.0f);
            const auto closes = [&] (float pedal)
            {
                const auto gain = VolumeLaw::pedalToGain (pedal);
                const auto on = windowsDb (soak::renderWithPedal (crunch, input, kRate, 32, gain));
                const auto off = windowsDb (soak::renderWithPedal (withGate (crunch, 0.0f), input, kRate, 32, gain));
                for (size_t w = (size_t) (soak::kNoteStart * kRate) / kWindow; w < on.size(); ++w)
                    if (on[w] < off[w] - 3.0)
                        return (double) (w * kWindow) / kRate;
                return -1.0;
            };
            const auto toe = closes (1.0f), partway = closes (0.6f);
            logMessage ("gate closes " + juce::String (toe - soak::kNoteStart, 2) + " s into the note at the toe, "
                        + juce::String (partway - soak::kNoteStart, 2) + " s with the pedal at 60 %");
            expectGreaterThan (toe, soak::kNoteStart + 1.0, "the gate never closed over the hum, or closed on the note");
            expectWithinAbsoluteError (partway, toe, 0.1, "the half-down pedal moved the gate");
        }

        beginTest ("hum-only gaps are still turned down in every factory preset; Off passes them");
        {
            std::vector<float> hum ((size_t) (kRate * 6.0), 0.0f);
            soak::addNoiseFloor (hum, kRate, -62.0f);
            // a note first, as in a pause between phrases
            auto input = soak::sustainedNote (kRate, 3.0, -12.0f, 0.6);
            soak::addNoiseFloor (input, kRate, -62.0f);
            input.insert (input.end(), hum.begin(), hum.end());
            for (const auto& preset : presets)
            {
                const auto lastSecond = [&] (const FxStackConfig& stack)
                {
                    const auto out = soak::renderWithPedal (stack, input, kRate, 32, 1.0f);
                    double sum = 0.0;
                    for (size_t i = out.size() - (size_t) kRate; i < out.size(); ++i)
                        sum += (double) out[i] * out[i];
                    return 10.0 * std::log10 (std::max (1.0e-20, sum / kRate));
                };
                const auto off = lastSecond (withGate (preset.stack, 0.0f));
                const auto on = lastSecond (withGate (preset.stack, 5.0f));
                const auto strong = lastSecond (withGate (preset.stack, 10.0f));
                logMessage (preset.name + ": hum gap " + juce::String (off, 1) + " dBFS off, " + juce::String (on, 1)
                            + " at 5, " + juce::String (strong, 1) + " at 10");
                expectLessThan (on, off - 12.0, preset.name + ": Gate 5 barely turns the hum down");
                expectLessThan (strong, on - 3.0, preset.name + ": Gate 10 is not stronger than Gate 5");
            }
        }

        beginTest ("the Gate parameter is appended, round-trips through save/load and old projects get the default");
        {
            const auto& info = fxTypeInfo (FxType::Amp);
            expectEquals (info.numParameters, 8);
            expectEquals (juce::String (info.parameters[AmpParam::Gate].name), juce::String ("Gate"));
            expect (info.parameters[AmpParam::Gate].offAtMinimum && ! info.parameters[AmpParam::Gate].hidden);
            expectEquals (kAmpGateDefault, 0.0f);
            expectEquals (info.parameters[AmpParam::Gate].initial, kAmpGateDefault);
            expect (info.parameters[AmpParam::Model].hidden, "Model keeps its index");
            expectEquals (defaultFxSlot (FxType::Amp).values[AmpParam::Gate], kAmpGateDefault);
            for (const auto& preset : presets)
                for (const auto& slot : preset.stack)
                    if (slot.type == FxType::Amp)
                        expectEquals (slot.values[AmpParam::Gate], kAmpGateDefault, preset.name);

            auto amp = defaultFxSlot (FxType::Amp);
            amp.values[AmpParam::Gate] = 2.5f;
            const auto loaded = ProjectIO::fxStackFromJson (juce::JSON::parse (juce::JSON::toString (ProjectIO::fxStackToJson ({ amp }))));
            expect (loaded.size() == 1 && loaded[0].values[AmpParam::Gate] == 2.5f, "Gate lost in save/load");
            amp.values[AmpParam::Gate] = 0.0f;
            const auto off = ProjectIO::fxStackFromJson (ProjectIO::fxStackToJson ({ amp }));
            expect (off.size() == 1 && off[0].values[AmpParam::Gate] == 0.0f, "Gate Off lost in save/load");

            // a project from before the Gate: seven amp values
            const auto old = juce::JSON::parse (R"([{"type":"amp","bypass":false,"mix":1.0,"values":[2,6.5,4,6,5,0.5,0]}])");
            const auto legacy = ProjectIO::fxStackFromJson (old);
            expect (legacy.size() == 1 && legacy[0].values[AmpParam::Gain] == 6.5f);
            expect (legacy.size() == 1 && legacy[0].values[AmpParam::Gate] == kAmpGateDefault, "an old project did not get the default Gate");
            const auto preset = FxPresets::fromJson (juce::JSON::parse (
                R"({"format":"loopmind-fx-preset","version":1,"name":"Old","fx":[{"type":"amp","values":[1,5,5,5,5,0,0]}]})"));
            expect (preset.has_value());
            if (preset)
                for (const auto& slot : preset->stack)
                    if (slot.type == FxType::Amp)
                        expectEquals (slot.values[AmpParam::Gate], kAmpGateDefault);
        }

        beginTest ("the gate runs and changes without allocating; the engine keys it before the volume pedal");
        {
            MixerFxStack stack (presets[1].stack);
            stack.prepare (kRate, 32);
            auto input = soak::sustainedNote (kRate, 3.0, -18.0f);
            soak::addNoiseFloor (input, kRate, -62.0f);
            std::array<float, 32> left {}, right {}, key {};
            const auto before = allocguard::count();
            for (size_t offset = 0; offset + 32 <= input.size(); offset += 32)
            {
                for (size_t i = 0; i < 32; ++i)
                {
                    key[i] = std::abs (input[offset + i]);
                    left[i] = right[i] = 0.36f * input[offset + i];
                }
                float* channels[] { left.data(), right.data() };
                allocguard::Scope guard;
                if (offset % 9600 == 0)
                    stack.setEffectParameter (FxType::Amp, AmpParam::Gate, (float) ((offset / 9600) % 11));
                stack.setGateKey (key.data());
                stack.process (channels, 2, 32);
            }
            expectEquals (allocguard::count() - before, 0LL);

            lmtest::Rig r;
            r.source = [] (int64_t clock, int) { return 0.5f * (float) std::sin ((double) clock * 0.05); };
            r.sizes = { 32 };
            auto probe = std::make_unique<KeyProbe>();
            auto* seen = probe.get();
            r.engine->setTrackChain (0, std::move (probe));
            // the board's volume-mode pedal (CC35, ExpressionPedal2) at 60 % of its travel
            juce::MidiBuffer pedal;
            pedal.addEvent (juce::MidiMessage::controllerEvent (1, 35, 76), 0);
            r.block (32, &pedal);
            expectWithinAbsoluteError (r.engine->getInputPedalGain(), VolumeLaw::pedalToGain (76.0f / 127.0f), 1.0e-6f);
            r.run (24000);   // the pedal's smoothing settles
            seen->inputPeak = seen->keyPeak = 0.0f;
            r.run (4800);
            expect (seen->keyed, "the engine gave the live chain no gate key while the pedal was down");
            expectWithinAbsoluteError (seen->keyPeak, 0.5f, 0.01f, "the key is not the guitar before the pedal");
            expectWithinAbsoluteError (seen->inputPeak, 0.5f * VolumeLaw::pedalToGain (76.0f / 127.0f), 0.01f);
            expectEquals (r.callbackAllocations, 0LL);
        }
    }
};

AmpGateTest ampGateTest;
} // namespace
