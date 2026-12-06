#include "engine/PitchDetector.h"

#include <juce_core/juce_core.h>

namespace lm
{
namespace
{
class TunerPitchTest final : public juce::UnitTest
{
public:
    TunerPitchTest() : UnitTest ("TunerPitch") {}

    void runTest() override
    {
        constexpr auto rate = 16000.0;
        std::array<float, 2048> input {};
        PitchDetector detector;

        beginTest ("Finds bass and guitar strings with overtones");
        for (const auto expected : { 41.20, 73.42, 82.41, 110.0, 146.83, 196.0, 246.94, 329.63 })
        {
            for (size_t i = 0; i < input.size(); ++i)
            {
                const auto phase = (double) i * expected * juce::MathConstants<double>::twoPi / rate;
                input[i] = (float) (0.22 * std::sin (phase) + 0.27 * std::sin (phase * 2.0)
                                                          + 0.12 * std::sin (phase * 3.0));
            }
            expectWithinAbsoluteError ((double) detector.frequency (input, rate), expected, 0.3);
        }

        beginTest ("Silence and unpitched noise show no note");
        input.fill (0.0f);
        expectEquals (detector.frequency (input, rate), 0.0f);

        juce::Random random { 928 };
        for (auto& sample : input)
            sample = random.nextFloat() * 0.5f - 0.25f;
        expectEquals (detector.frequency (input, rate), 0.0f);
    }
};

TunerPitchTest tunerPitchTest;
} // namespace
} // namespace lm
