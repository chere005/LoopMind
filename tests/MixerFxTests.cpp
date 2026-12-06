#include "AllocGuard.h"
#include "engine/MixerFx.h"

#include <juce_core/juce_core.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>

namespace
{
using namespace lm;

template <size_t Samples>
void process (InputProcessor& stack, std::array<float, Samples>& first, std::array<float, Samples>* second = nullptr)
{
    float* channels[] { first.data(), second != nullptr ? second->data() : nullptr };
    allocguard::Scope guard;
    stack.process (channels, second != nullptr ? 2 : 1, (int) Samples);
}

class MixerFxTest : public juce::UnitTest
{
public:
    MixerFxTest() : juce::UnitTest ("MixerFxStack", "Mixer FX") {}

    void runTest() override
    {
        beginTest ("serial processing follows slot order and declares zero latency");
        {
            auto gain = defaultFxSlot (FxType::Gain);
            gain.values[0] = 12.0f;
            auto drive = defaultFxSlot (FxType::Drive);
            MixerFxStack forward ({ gain, drive });
            MixerFxStack reverse ({ drive, gain });
            forward.prepare (48000.0, 21);
            reverse.prepare (48000.0, 21);

            // A 2 kHz tone (the Tube Screamer drive passes DC linearly): gain before the
            // clipper squashes, gain after it does not.
            std::array<float, 256> first, second;
            for (size_t i = 0; i < first.size(); ++i)
                first[i] = 0.3f * (float) std::sin (2.0 * 3.14159265358979 * 2000.0 * (double) i / 48000.0);
            second = first;
            process (forward, first);
            process (reverse, second);
            const auto peak = [] (const auto& x)
            { return std::accumulate (x.begin() + 128, x.end(), 0.0f, [] (float m, float v) { return std::max (m, std::abs (v)); }); };
            expectGreaterThan (peak (first), 0.0f);
            expectGreaterThan (peak (second), peak (first) + 0.1f);
            expectEquals (forward.latencySamples(), 0);
        }

        beginTest ("wet/dry and live bypass ramp without changing the processing order");
        {
            auto gain = defaultFxSlot (FxType::Gain);
            gain.values[0] = 6.0f;
            gain.mix = 0.5f;
            MixerFxStack stack ({ gain });
            stack.prepare (48000.0, 17);

            std::array<float, 600> samples;
            samples.fill (0.25f);
            process (stack, samples);
            const auto partial = 0.125f * (1.0f + std::pow (10.0f, 0.3f));
            expectWithinAbsoluteError (samples.front(), partial, 0.0001f);

            expect (stack.toggleEffect (FxType::Gain));
            expect (stack.readSlot (0).value_or (FxSlotConfig {}).bypassed);
            samples.fill (0.25f);
            process (stack, samples);
            expectWithinAbsoluteError (samples.front(), partial, 0.002f);
            expectWithinAbsoluteError (samples.back(), 0.25f, 0.0001f);
            expect (! stack.toggleEffect (FxType::Chorus));
        }

        beginTest ("live config edits preserve the delay tail and reject a structural change");
        {
            auto delay = defaultFxSlot (FxType::Delay);
            delay.values = { 10.0f, 0.0f, 5000.0f };
            delay.mix = 0.5f;
            MixerFxStack stack ({ delay });
            stack.prepare (48000.0, 37);

            std::array<float, 240> left {}, right {};
            left.front() = 1.0f;
            process (stack, left, &right);
            // Delay is an ambience effect: at 50 % mix the dry signal stays at unity.
            expectWithinAbsoluteError (left.front(), 1.0f, 0.0001f);
            expectWithinAbsoluteError (left.back(), 0.0f, 0.0001f);

            auto edit = delay;
            edit.values[1] = 0.4f;
            expect (stack.updateConfig ({ edit }));
            expect (! stack.updateConfig ({ defaultFxSlot (FxType::Reverb) }));
            expect (! stack.updateConfig ({}));
            expectWithinAbsoluteError (stack.readSlot (0)->values[1], 0.4f, 0.0001f);

            std::array<float, 300> nextLeft {}, nextRight {};
            process (stack, nextLeft, &nextRight);
            // The 10 ms echo arrives on time, full level at 50 % mix, through the repeat filters.
            expectWithinAbsoluteError (nextLeft[239], 0.0f, 0.0001f);
            expectGreaterThan (nextLeft[240], 0.4f);
            expectLessThan (nextLeft[240], 1.0f);
            expect (std::all_of (nextRight.begin(), nextRight.end(), [] (float value) { return value == 0.0f; }));
        }

        beginTest ("time-based effects and live edits allocate nothing in the callback");
        {
            MixerFxStack stack ({ defaultFxSlot (FxType::HighPass), defaultFxSlot (FxType::Drive),
                                  defaultFxSlot (FxType::Chorus), defaultFxSlot (FxType::Delay),
                                  defaultFxSlot (FxType::Reverb) });
            stack.prepare (44100.0, 64);
            std::array<float, 257> left {}, right {};
            left.front() = 0.5f;
            right.front() = -0.25f;

            const auto before = allocguard::count();
            for (int i = 0; i < 32; ++i)
            {
                if (i == 8)
                {
                    allocguard::Scope guard;
                    stack.toggleEffect (FxType::Reverb);
                }
                process (stack, left, &right);
            }
            expectEquals (allocguard::count() - before, 0LL);
            expect (std::all_of (left.begin(), left.end(), [] (float value) { return std::isfinite (value); }));
        }

        beginTest ("effect defaults and IDs are stable and external values are clamped");
        {
            for (int type = 0; type < (int) FxType::Count; ++type)
            {
                const auto fx = (FxType) type;
                const auto& details = fxTypeInfo (fx);
                expect (fxTypeFromId (details.id) == fx);
                const auto defaults = defaultFxSlot (fx);
                expectWithinAbsoluteError (defaults.mix, details.initialMix, 0.0001f);
                for (int i = 0; i < details.numParameters; ++i)
                    expectWithinAbsoluteError (defaults.values[(size_t) i], details.parameters[(size_t) i].initial, 0.0001f);
            }

            auto gain = defaultFxSlot (FxType::Gain);
            gain.mix = std::numeric_limits<float>::quiet_NaN();
            gain.values[0] = 300.0f;
            MixerFxStack stack ({ gain });
            const auto slot = stack.readSlot (0);
            expect (slot.has_value());
            if (slot)
            {
                expectWithinAbsoluteError (slot->mix, 1.0f, 0.0001f);
                expectWithinAbsoluteError (slot->values[0], 18.0f, 0.0001f);
            }
            expect (! stack.readSlot (-1).has_value());
            expect (! fxTypeFromId ("other").has_value());
        }

        beginTest ("live wah position and a captured replay state are independent");
        {
            auto wah = defaultFxSlot (FxType::Wah);
            wah.values[0] = 0.0f;
            MixerFxStack live ({ wah });
            MixerFxPlayback playback;
            live.prepare (48000.0, 64);
            playback.prepare (48000.0, 64);
            const auto heel = live.snapshot();
            playback.setState (heel);
            expect (live.setWahPosition (1.0f));
            const auto toe = live.snapshot();
            expectEquals (heel.slots[0].values[0], 0.0f);
            expectEquals (toe.slots[0].values[0], 1.0f);

            std::array<float, 512> reference {}, sweep {};
            for (size_t i = 0; i < reference.size(); ++i)
                reference[i] = sweep[i] = 0.5f * std::sin ((float) i * 0.07f);
            const auto allocations = allocguard::count();
            process (playback, reference);
            {
                allocguard::Scope guard;
                playback.setState (toe);
            }
            process (playback, sweep);
            expectEquals (allocguard::count() - allocations, 0LL);
            expectGreaterThan (std::abs (reference[400] - sweep[400]), 0.01f);
        }

        beginTest ("captured bypass changes ramp from the wet signal to dry");
        {
            FxState state;
            state.count = 1;
            state.slots[0] = defaultFxSlot (FxType::Gain);
            state.slots[0].values[0] = 6.0f;
            MixerFxPlayback playback;
            playback.prepare (48000.0, 64);
            playback.setState (state);
            std::array<float, 512> samples;
            samples.fill (0.25f);
            process (playback, samples);
            const auto wet = samples.back();
            state.slots[0].bypassed = true;
            const auto allocations = allocguard::count();
            {
                allocguard::Scope guard;
                playback.setState (state);
            }
            samples.fill (0.25f);
            process (playback, samples);
            expectWithinAbsoluteError (samples.front(), wet, 0.002f);
            expectWithinAbsoluteError (samples.back(), 0.25f, 0.0001f);
            expectEquals (allocguard::count() - allocations, 0LL);
        }
    }
};

MixerFxTest mixerFxTest;
} // namespace
