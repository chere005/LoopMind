// LoopMind Stack (plugins/stack/src): shared soft limiter, group registry, DSP and saved state.

#include "AllocGuard.h"
#include "engine/SoftLimit.h"
#include "StackDsp.h"
#include "StackGroup.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <limits>
#include <vector>

namespace
{
using namespace lm;

constexpr float kOldKnee = 0.891251f;

// The engine's original outputSoftLimit, kept here as the reference.
float oldLimit (float x)
{
    const auto magnitude = std::abs (x);
    if (! (magnitude > kOldKnee))
        return std::isnan (x) ? 0.0f : x;
    const auto room = 1.0f - kOldKnee;
    const auto limited = kOldKnee + room * std::tanh ((magnitude - kOldKnee) / room);
    return x < 0.0f ? -limited : limited;
}

float dbOfGain (float g) { return 20.0f * std::log10 (g); }

/** Runs `blocks` blocks of a constant input through the DSP; returns the last block's result. */
StackDspResult run (StackDspState& state, float input, float targetGain, bool limit, float ceilingDb,
                    int blocks, float& lastOut)
{
    std::vector<float> left (256), right (256);
    StackDspResult result;
    for (int b = 0; b < blocks; ++b)
    {
        std::fill (left.begin(), left.end(), input);
        std::fill (right.begin(), right.end(), input);
        float* ch[] = { left.data(), right.data() };
        result = stackProcess (ch, 2, 256, targetGain, limit, ceilingDb, state);
        lastOut = left.back();
    }
    return result;
}

class StackTests : public juce::UnitTest
{
public:
    StackTests() : juce::UnitTest ("StackPlugin", "LoopMind") {}

    void runTest() override
    {
        beginTest ("softLimit matches the engine's limiter");
        {
            for (float x : { 0.0f, 0.3f, -0.5f, 0.89f, kOldKnee, 0.9f, -1.2f, 2.0f, -8.0f })
                expectEquals (softLimit (x), oldLimit (x));
            expectEquals (softLimit (0.5f), 0.5f);
            expectWithinAbsoluteError (softLimit (kOldKnee + 1.0e-5f), kOldKnee, 1.0e-4f);
            expect (softLimit (1.2f) < 1.0f && softLimit (1.2f) > kOldKnee);
            expect (softLimit (100.0f) <= 1.0f && softLimit (-100.0f) >= -1.0f);
            expectEquals (softLimit (std::numeric_limits<float>::quiet_NaN()), 0.0f);
            expect (softLimit (3.0f, 0.5f) < 1.0f);
            expectEquals (softLimit (0.4f, 0.5f), 0.4f);
        }

        beginTest ("Loop and Live trims settle to their gains");
        {
            StackGroup g;
            float out = 0.0f;
            StackDspState loop, live;
            run (loop, 0.1f, stackDbToGain (g.trimDbFor (StackRole::Loop)), false, -1.0f, 4, out);
            expectWithinAbsoluteError (dbOfGain (out / 0.1f), -1.5f, 0.01f);
            run (live, 0.1f, stackDbToGain (g.trimDbFor (StackRole::Live)), false, -1.0f, 4, out);
            expectWithinAbsoluteError (dbOfGain (out / 0.1f), 1.0f, 0.01f);
        }

        beginTest ("A gain change ramps inside the block");
        {
            StackDspState state;
            float out = 0.0f;
            run (state, 0.5f, 1.0f, false, -1.0f, 1, out);
            std::vector<float> a (256, 0.5f);
            float* ch[] = { a.data() };
            stackProcess (ch, 1, 256, 2.0f, false, -1.0f, state);
            expect (a.front() > 0.5f && a.front() < 0.52f);
            expectWithinAbsoluteError (a.back(), 1.0f, 1.0e-4f);
        }

        beginTest ("Bus limits above the ceiling and reports reduction");
        {
            StackDspState state;
            float out = 0.0f;
            const auto ceilingDb = -3.0f;
            const auto ceiling = stackDbToGain (ceilingDb);
            auto result = run (state, 2.0f, 1.0f, true, ceilingDb, 2, out);
            expect (out < 1.0f && out > ceiling);
            expect (result.peak < 1.0f);
            expect (result.reductionDb > 3.0f);
            result = run (state, 0.5f, 1.0f, true, ceilingDb, 1, out);   // below -3 dBFS: untouched
            expectEquals (out, 0.5f);
            expectEquals (result.reductionDb, 0.0f);
            result = run (state, 2.0f, 1.0f, false, ceilingDb, 1, out);  // limiter off
            expectEquals (out, 2.0f);
            expectEquals (result.reductionDb, 0.0f);
        }

        beginTest ("Groups are independent");
        {
            auto& one = StackGroups::get (0);
            auto& two = StackGroups::get (1);
            one.reset();
            two.reset();
            two.setLoopTrimDb (-4.0f);
            expectEquals (two.trimDbFor (StackRole::Loop), -4.0f);
            expectEquals (one.trimDbFor (StackRole::Loop), -1.5f);
            expect (&StackGroups::get (1) == &two);
            expectEquals (one.trimDbFor (StackRole::Live), 1.0f);
            expectEquals (one.trimDbFor (StackRole::Bus), 0.0f);
            two.setLoopTrimDb (99.0f);
            expectEquals (two.loopTrimDb(), 6.0f);
            expect (two.revision() != one.revision());
            one.reset();
            two.reset();
        }

        beginTest ("Registry counts follow register, unregister and role change");
        {
            auto& g = StackGroups::get (2);
            g.reset();
            const auto a = g.addInstance (StackRole::Loop);
            const auto b = g.addInstance (StackRole::Loop);
            const auto c = g.addInstance (StackRole::Bus);
            expect (a >= 0 && b >= 0 && c >= 0 && a != b);
            expectEquals (g.count (StackRole::Loop), 2);
            expectEquals (g.count (StackRole::Live), 0);
            expectEquals (g.count (StackRole::Bus), 1);
            g.setInstanceRole (b, StackRole::Live);
            expectEquals (g.count (StackRole::Loop), 1);
            expectEquals (g.count (StackRole::Live), 1);
            g.publishPeak (c, 0.7f);
            g.publishReduction (c, 2.5f);
            expectEquals (g.maxPeak (StackRole::Bus), 0.7f);
            expectEquals (g.busReductionDb(), 2.5f);
            g.removeInstance (a);
            expectEquals (g.totalCount(), 2);
            g.removeInstance (b);
            g.removeInstance (c);
            expectEquals (g.totalCount(), 0);
            expectEquals (g.busReductionDb(), 0.0f);

            std::vector<int> slots;   // fill every slot, then one more
            for (int i = 0; i < StackGroup::kSlots; ++i)
                slots.push_back (g.addInstance (StackRole::Loop));
            expectEquals (g.addInstance (StackRole::Loop), -1);
            for (auto s : slots)
                g.removeInstance (s);
            g.reset();
        }

        beginTest ("Seed applies only to an unseeded group");
        {
            auto& g = StackGroups::get (3);
            g.reset();
            StackValues first;
            first.loopTrimDb = -3.0f;
            first.limiterOn = false;
            StackValues second;
            second.loopTrimDb = -6.0f;
            expect (g.seed (first));
            expect (! g.seed (second));
            expectEquals (g.loopTrimDb(), -3.0f);
            expect (! g.limiterOn());
            g.reset();
            g.setBusTrimDb (1.0f);   // an edit also counts as seeded
            expect (! g.seed (first));
            expectEquals (g.loopTrimDb(), -1.5f);
            g.reset();

            // a project closes (its last instance goes) and the next one opens: its values apply
            const auto a = g.addInstance (StackRole::Loop);
            expect (g.seed (first));
            g.removeInstance (a);
            expect (! g.isSeeded());
            const auto b = g.addInstance (StackRole::Loop);
            expect (g.seed (second));
            expectEquals (g.loopTrimDb(), -6.0f);
            g.removeInstance (b);
            g.reset();
        }

        beginTest ("Saved state round-trips and falls back to defaults");
        {
            StackSettings in;
            in.group = 5;
            in.role = StackRole::Bus;
            in.values = { -2.5f, 3.0f, 1.5f, -4.0f, false };
            const auto xml = stackSettingsToXml (in);
            const auto parsed = juce::XmlDocument::parse (xml->toString());
            expect (parsed != nullptr);
            StackSettings out;
            expect (stackSettingsFromXml (*parsed, out));
            expectEquals (out.group, 5);
            expect (out.role == StackRole::Bus);
            expectEquals (out.values.loopTrimDb, -2.5f);
            expectEquals (out.values.liveTrimDb, 3.0f);
            expectEquals (out.values.busTrimDb, 1.5f);
            expectEquals (out.values.ceilingDb, -4.0f);
            expect (! out.values.limiterOn);

            juce::XmlElement bare ("LoopMindStack");
            bare.setAttribute ("group", 99);
            expect (stackSettingsFromXml (bare, out));
            expectEquals (out.group, kStackGroups - 1);
            expectEquals (out.values.loopTrimDb, -1.5f);
            juce::XmlElement other ("Other");
            expect (! stackSettingsFromXml (other, out));
        }

        beginTest ("Host notice shows only while the instance is alone");
        {
            const juce::String logic ("/Applications/Logic Pro.app"), hosting ("/System/Library/AUHostingServiceXPC_arm64");
            // unknown host (Audacity): a hint, only when alone
            const auto hint = stackHostNotice ("C:\\Audacity\\audacity.exe", true, 1);
            expect (hint.startsWith ("Only this instance is linked."));
            expect (hint.contains ("may run each plugin in its own process"));
            expect (! hint.contains ("runs plugins in separate processes"));
            expect (stackHostNotice ("C:\\Audacity\\audacity.exe", true, 2).isEmpty());
            expect (stackHostNotice ("C:\\Audacity\\audacity.exe", true, 0).isEmpty());
            // known out-of-process host: the statement, also only when alone
            expect (stackHostNotice (hosting, false, 1).contains ("runs plugins in separate processes"));
            expect (stackHostNotice (hosting, false, 3).isEmpty());
            // known in-process host: nothing
            expect (stackHostNotice (logic, false, 1).isEmpty());
        }

        beginTest ("Processing and meter publishing allocate nothing");
        {
            auto& g = StackGroups::get (4);
            g.reset();
            const auto slot = g.addInstance (StackRole::Bus);
            std::vector<float> left (512, 1.5f), right (512, -1.5f);
            float* ch[] = { left.data(), right.data() };
            StackDspState state;
            allocguard::reset();
            {
                allocguard::Scope scope;
                for (int i = 0; i < 50; ++i)
                {
                    const auto r = stackProcess (ch, 2, 512, stackDbToGain (g.trimDbFor (StackRole::Bus)),
                                                 g.limiterOn(), g.ceilingDb(), state);
                    g.publishPeak (slot, r.peak);
                    g.publishReduction (slot, r.reductionDb);
                    (void) g.maxPeak (StackRole::Bus);
                    (void) g.revision();
                }
            }
            expectEquals ((int) allocguard::count(), 0);
            g.removeInstance (slot);
            g.reset();
        }
    }
};

static StackTests stackTests;
} // namespace
