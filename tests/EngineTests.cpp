// Offline, sample-accurate engine tests. Every process() call runs under the allocation
// guard (see TestRig.h); each test also asserts that the callback never allocated.

#include "TestRig.h"
#include "midi/FbvShortboard.h"
#include "model/AppSettings.h"

#include <cmath>

using namespace lm;
using namespace lmtest;

namespace
{
const juce::String kCategory = "LoopMind";

juce::MidiBuffer ccAt (int cc, int value, int offset, int channel = 1)
{
    juce::MidiBuffer mb;
    mb.addEvent (juce::MidiMessage::controllerEvent (channel, cc, value), offset);
    return mb;
}

void pushCC (Engine& e, int cc, int value, int channel = 1)
{
    const uint8_t d[3] = { (uint8_t) (0xb0 | (channel - 1)), (uint8_t) cc, (uint8_t) value };
    e.pushMidi (d, 3);
}

int64_t barLen (double sr, double bpm, int num = 4, int den = 4)
{
    juce::ignoreUnused (num);
    return (int64_t) std::llround (sr * 60.0 / bpm * 4.0 / den * num);
}

double barLenD (double sr, double bpm, int num = 4, int den = 4)
{
    return sr * 60.0 / bpm * 4.0 / den * num;
}
} // namespace

//==============================================================================
class RecordLengthFreeModeTest : public juce::UnitTest
{
public:
    RecordLengthFreeModeTest() : juce::UnitTest ("RecordLengthFreeMode", kCategory) {}

    void runTest() override
    {
        for (int bs : { 32, 64, 100, 128, 441, 512, 1000 })
        {
            beginTest ("free mode, block size " + juce::String (bs));
            Rig r;
            r.sizes = { bs };
            r.run (1000);
            expect (! r.engine->transport().running.load());

            // first recording defines the master loop, starts immediately
            r.cycle (0, 0);
            r.run (bs);
            expect (r.state (0, 0) == ClipState::Recording);
            expectEquals ((juce::int64) r.anchor (0, 0), (juce::int64) 0);

            const int64_t len = 100003;
            r.runTo (len);
            r.cycle (0, 0);
            r.run (bs);
            expect (r.state (0, 0) == ClipState::Playing);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) len);
            expectEquals ((juce::int64) r.engine->transport().masterLength.load(), (juce::int64) len);

            const auto bars = TempoGrid::autoBarsForLength (r.sr, len, 4, 4);
            expectWithinAbsoluteError (r.engine->transport().bpm.load(),
                                       TempoGrid::bpmForLength (r.sr, len, bars, 4, 4), 1.0e-9);
            // the take fades in, and what arrives in the 5 ms after the close is folded, fading
            // out, into its start: the loop's end runs into its start
            const auto fade = r.declick();
            r.run (fade);
            expect (! r.slot (0, 0).capturing.load());
            const auto played = [&] (int64_t i) { return r.rampAt (i); };
            for (const auto w : { (int64_t) 0, (int64_t) 1, fade / 2, fade - 1 })
                expect (Rig::same (r.sample (0, 0, w), r.takeSample (w, len, played)), "the seam, sample " + juce::String (w));
            expect (Rig::same (r.sample (0, 0, 0), r.rampAt (0) * (1.0f / (float) (fade + 1))
                                                   + r.rampAt (len) * ((float) fade / (float) (fade + 1))));
            expectEquals (r.sample (0, 0, fade), r.rampAt (fade));   // after the fade: every sample as it came in
            expectEquals (r.sample (0, 0, 12345), r.rampAt (12345));
            expectEquals (r.sample (0, 0, len - 1), r.rampAt (len - 1));

            expectEquals ((juce::int64) r.engine->transport().sceneLength[0].load(), (juce::int64) len);

            // later recordings in the scene start at once and are phase-locked: audio played at
            // loop position p is stored at p (anchor = the scene boundary before the press).
            // Length k * L, k = the span from start press to close press in loops, rounded half up.
            const auto seamFade = (int64_t) std::llround (Engine::kWrapSeamFadeSeconds * r.sr);
            const auto tailFade = (int64_t) std::llround (Engine::kTailFadeSeconds * r.sr);
            expectEquals ((juce::int64) seamFade, (juce::int64) fade);   // the overshoot fades out under the take's fade-in
            const auto settle = [&] { r.run (3 * bs); };   // service() folds and installs
            // press at loop offset d (in the next loop), close `span` later; returns the anchor
            const auto take = [&] (int t, int64_t d, int64_t span)
            {
                const auto a = (r.pos() / len + 1) * len;
                r.runTo (a + d);
                r.cycleNow (t, 0);
                expect (r.state (t, 0) == ClipState::Recording);
                expectEquals ((juce::int64) r.anchor (t, 0), (juce::int64) a);
                r.runTo (a + d + span);
                r.cycleNow (t, 0);
                return a;
            };
            const auto clear = [&] (int t) { r.post (Command::Type::Clear, t, 0); r.run (bs); };
            const auto near = [&] (float v, float want, const juce::String& what)
            { expectWithinAbsoluteError (v, want, 1.0e-3f * std::abs (want) + 1.0e-3f, what); };

            {
                // span 1.2 L, started 0.3 L late: 1 loop, ends at the close press; the
                // overshoot (0.5 L) completes the silent start and fades out under the take's
                // fade-in, its complement
                const auto d = (int64_t) std::llround (0.3 * (double) len);
                const auto a = take (1, d, (int64_t) std::llround (1.2 * (double) len));
                expect (r.state (1, 0) == ClipState::Playing, "closed at the press");
                expectEquals ((juce::int64) r.length (1, 0), (juce::int64) len);
                expect (r.slot (1, 0).wrapPending.load());
                settle();
                expect (! r.slot (1, 0).wrapPending.load());
                expect (! r.slot (1, 0).capturing.load());
                expectEquals ((juce::int64) r.slot (1, 0).audio.load()->capacity, (juce::int64) len);
                near (r.sample (1, 0, 0), r.rampAt (a + len), "overshoot wraps to the start");
                near (r.sample (1, 0, d - 1), r.rampAt (a + len + d - 1), "fills up to the take");
                near (r.sample (1, 0, d + seamFade + 5), r.rampAt (a + d + seamFade + 5), "the take itself");
                near (r.sample (1, 0, len - 1), r.rampAt (a + len - 1), "the take's end stays");
                for (const auto i : { (int64_t) 0, seamFade / 2, seamFade - 1 })
                    expect (Rig::same (r.sample (1, 0, d + i), r.rampAt (a + d + i) * r.fadeIn (i)
                                                               + r.rampAt (a + len + d + i) * Rig::fadeOut (i, seamFade)),
                            "the seam: the take fades in, the overshoot out, sample " + juce::String (i));
                expectEquals (r.sample (1, 0, d + seamFade), r.rampAt (a + d + seamFade), "after the seam: the take only");

                // overdub on the folded clip is unchanged: layers on top, undo restores it
                const auto before = r.sample (1, 0, 0);
                r.cycleNow (1, 0);
                expect (r.state (1, 0) == ClipState::Overdubbing);
                r.run (len);
                r.cycleNow (1, 0);
                expect (r.state (1, 0) == ClipState::Playing);
                expectEquals (r.slot (1, 0).layerCount.load(), 2);
                r.post (Command::Type::Undo, 1, 0);
                r.run (fade);   // the layer ends on its fade-out first, then it goes
                settle();
                expectEquals (r.slot (1, 0).layerCount.load(), 1);
                near (r.sample (1, 0, 0), before, "undo returns to the folded take");
                clear (1);
            }
            {
                // started 10 samples after the boundary: the overshoot fills those and fades out
                // under the take's fade-in, across the loop seam; nothing is stacked on the take
                const auto a = take (1, 10, (int64_t) std::llround (1.2 * (double) len));
                expect (r.state (1, 0) == ClipState::Playing);
                expectEquals ((juce::int64) r.length (1, 0), (juce::int64) len);
                settle();
                expectEquals (r.sample (1, 0, 0), r.rampAt (a + len), "the loop starts on the overshoot");
                expectEquals (r.sample (1, 0, 9), r.rampAt (a + len + 9));
                for (const auto i : { (int64_t) 0, seamFade / 2, seamFade - 1 })
                    expect (Rig::same (r.sample (1, 0, 10 + i), r.rampAt (a + 10 + i) * r.fadeIn (i)
                                                                + r.rampAt (a + len + 10 + i) * Rig::fadeOut (i, seamFade)),
                            "the seam: the take fades in, the overshoot out, sample " + juce::String (i));
                expectEquals (r.sample (1, 0, 10 + seamFade), r.rampAt (a + 10 + seamFade), "after the fade: the take only");
                expectEquals (r.sample (1, 0, len / 10), r.rampAt (a + len / 10), "no duplicate stacked");
                clear (1);
            }
            {
                // started 0.8 L late, span 0.4 L: 1 loop; the overshoot (0.2 L) ends inside the
                // silent start and fades out there
                const auto d = (int64_t) std::llround (0.8 * (double) len);
                const auto a = take (1, d, (int64_t) std::llround (0.4 * (double) len));
                const auto o = r.pos() - 1 - (a + len);
                expect (r.state (1, 0) == ClipState::Playing);
                expectEquals ((juce::int64) r.length (1, 0), (juce::int64) len);
                settle();
                near (r.sample (1, 0, 100), r.rampAt (a + len + 100), "phrase completed at the start");
                expect (std::abs (r.sample (1, 0, o - 1)) < 0.01f * r.rampAt (a + len + o - 1), "overshoot end faded");
                near (r.sample (1, 0, o - tailFade - 1), r.rampAt (a + len + o - tailFade - 1), "before the fade");
                expectEquals (r.sample (1, 0, o + 100), 0.0f);
                expect (Rig::same (r.sample (1, 0, d + 10), r.rampAt (a + d + 10) * r.fadeIn (10)), "the take fades in");
                expectEquals (r.sample (1, 0, d + fade), r.rampAt (a + d + fade), "the take");
                clear (1);
            }
            {
                // span 1.6 L: 2 loops, keeps recording to 2 L
                const auto a = take (1, 777, (int64_t) std::llround (1.6 * (double) len));
                expect (r.state (1, 0) == ClipState::Recording);
                expect (r.slot (1, 0).getPending() == Pending::EndRecord);
                r.runTo (a + 2 * len - 1);
                expect (r.state (1, 0) == ClipState::Recording);
                r.runTo (a + 2 * len);
                r.run (1);
                expect (r.state (1, 0) == ClipState::Playing);
                expectEquals ((juce::int64) r.length (1, 0), (juce::int64) (2 * len));
                expectEquals (r.sample (1, 0, 2 * len - 1), r.rampAt (a + 2 * len - 1));
                r.run (fade);
                settle();
                expect (! r.slot (1, 0).wrapPending.load());
                expect (! r.slot (1, 0).capturing.load());
                // before the press the loop is silent, but for its first 5 ms: what arrived just
                // past the loop end fades out there, so the take's end is not cut off at the seam
                const auto in = [&] (int64_t i) { return r.rampAt (a + i); };
                for (const auto w : { (int64_t) 0, fade / 2, fade - 1, fade, (int64_t) 776, (int64_t) 777, (int64_t) 787, 777 + fade - 1 })
                    expect (Rig::same (r.sample (1, 0, w), r.takeSample (w, 2 * len, in, 777)), "sample " + juce::String (w));
                expectEquals (r.sample (1, 0, 0), r.rampAt (a + 2 * len) * ((float) fade / (float) (fade + 1)));
                expectEquals (r.sample (1, 0, fade), 0.0f);
                expectEquals (r.sample (1, 0, 776), 0.0f);
                expectEquals (r.sample (1, 0, 777 + fade), r.rampAt (a + 777 + fade));
                clear (1);
            }
            {
                // span 0.4 L: 1 loop, keeps recording to L
                const auto a = take (1, 99, (int64_t) std::llround (0.4 * (double) len));
                expect (r.state (1, 0) == ClipState::Recording);
                r.runTo (a + len);
                r.run (1);
                expect (r.state (1, 0) == ClipState::Playing);
                expectEquals ((juce::int64) r.length (1, 0), (juce::int64) len);
                expectEquals (r.sample (1, 0, len - 1), r.rampAt (a + len - 1));
                clear (1);
            }
            {
                // exactly 1.5 L rounds up to 2 loops; a sample less is 1 loop (L is odd here)
                const auto half3 = (3 * len + 1) / 2;   // smallest span >= 1.5 L
                take (1, 50, half3);
                expect (r.state (1, 0) == ClipState::Recording);
                expectEquals ((juce::int64) r.slot (1, 0).getPending(), (juce::int64) Pending::EndRecord);
                r.runTo ((r.pos() / len + 1) * len);
                r.run (1);
                expectEquals ((juce::int64) r.length (1, 0), (juce::int64) (2 * len));
                clear (1);

                take (1, 50, half3 - 1);
                expect (r.state (1, 0) == ClipState::Playing);
                expectEquals ((juce::int64) r.length (1, 0), (juce::int64) len);
                clear (1);
            }
            {
                // span 2.4 L: 2 loops, closed at the press (0.4 L past 2 L)
                const auto a = take (1, 50, (int64_t) std::llround (2.4 * (double) len));
                expect (r.state (1, 0) == ClipState::Playing);
                expectEquals ((juce::int64) r.length (1, 0), (juce::int64) (2 * len));
                settle();
                near (r.sample (1, 0, len), r.rampAt (a + len), "second loop");
                near (r.sample (1, 0, len / 10), r.rampAt (a + len / 10), "no duplicate stacked");
                clear (1);
            }

            expectEquals (r.callbackAllocations, 0LL);
        }
    }
};

//==============================================================================
class RecordLengthTempoModeTest : public juce::UnitTest
{
public:
    RecordLengthTempoModeTest() : juce::UnitTest ("RecordLengthTempoMode", kCategory) {}

    void runTest() override
    {
        beginTest ("120 BPM 4/4 @ 48 kHz, quantize bar");
        {
            Rig r;
            r.sizes = { 128 };
            r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
            r.post (Command::Type::SetTempo, 0, 0, 0, 120.0);
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Bar);
            r.post (Command::Type::TransportPlay);
            r.run (128);
            const auto bar = barLen (r.sr, 120.0);
            expectEquals ((juce::int64) bar, (juce::int64) 96000);

            r.runTo (50000);
            r.cycle (0, 0);
            r.run (128);
            expect (r.state (0, 0) == ClipState::ArmedRecord);
            expect (r.slot (0, 0).getPending() == Pending::Record);
            r.runTo (bar - 1);
            expect (r.state (0, 0) == ClipState::ArmedRecord);
            r.runTo (bar);
            expect (r.state (0, 0) == ClipState::Recording);
            expectEquals ((juce::int64) r.anchor (0, 0), (juce::int64) bar);

            // 2.3 bars -> 2 bars, immediately
            r.runTo (bar + (int64_t) std::llround (2.3 * (double) bar));
            r.cycle (0, 0);
            r.run (128);
            expect (r.state (0, 0) == ClipState::Playing);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) (2 * bar));
            // (closed 0.3 bars late: what was played just past the 2 bars is folded into the start)
            const auto played = [&] (int64_t i) { return r.rampAt (bar + i); };
            for (const auto w : { (int64_t) 0, r.declick() / 2, r.declick() - 1, r.declick(), bar })
                expect (Rig::same (r.sample (0, 0, w), r.takeSample (w, 2 * bar, played)), "sample " + juce::String (w));
            expectEquals (r.sample (0, 0, r.declick()), r.rampAt (bar + r.declick()));
            expectEquals (r.sample (0, 0, 2 * bar - 1), r.rampAt (3 * bar - 1));

            // 1.7 bars -> keeps recording to exactly 2 bars
            r.cycle (1, 0);
            r.run (1);
            const auto start = ((r.pos() + bar - 1) / bar) * bar;
            r.runTo (start);
            expect (r.state (1, 0) == ClipState::Recording);
            expectEquals ((juce::int64) r.anchor (1, 0), (juce::int64) start);
            r.runTo (start + (int64_t) std::llround (1.7 * (double) bar));
            r.cycle (1, 0);
            r.run (128);
            expect (r.state (1, 0) == ClipState::Recording);
            r.runTo (start + 2 * bar);
            expect (r.state (1, 0) == ClipState::Playing);
            expectEquals ((juce::int64) r.length (1, 0), (juce::int64) (2 * bar));
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("non-integer bar length: 133 BPM @ 44.1 kHz");
        {
            Rig r (44100.0);
            r.sizes = { 441 };
            r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
            r.post (Command::Type::SetTempo, 0, 0, 0, 133.0);
            r.post (Command::Type::TransportPlay);
            r.run (441);
            const auto bar = barLenD (r.sr, 133.0);

            r.runTo (1000);
            r.cycle (0, 0);
            r.runTo ((int64_t) std::llround (bar) + 10);
            expectEquals ((juce::int64) r.anchor (0, 0), (juce::int64) std::llround (bar));

            r.runTo (r.anchor (0, 0) + (int64_t) std::llround (2.6 * bar));
            r.cycle (0, 0);
            r.runTo (r.anchor (0, 0) + (int64_t) std::llround (3.0 * bar) + 5);
            expect (r.state (0, 0) == ClipState::Playing);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) std::llround (3.0 * bar));
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("count-in: recording starts after the count-in bars");
        {
            Rig r;
            r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
            r.post (Command::Type::SetTempo, 0, 0, 0, 120.0);
            r.post (Command::Type::SetCountIn, 0, 0, 1);
            r.cycle (0, 0);
            r.run (64);
            expect (r.state (0, 0) == ClipState::ArmedRecord);
            expect (r.engine->transport().countingIn.load());
            r.runTo (96000);
            expect (r.state (0, 0) == ClipState::Recording);
            expectEquals ((juce::int64) r.anchor (0, 0), (juce::int64) 96000);
            expectEquals (r.callbackAllocations, 0LL);
        }
    }
};

//==============================================================================
class QuantizedStartAcrossBlocksTest : public juce::UnitTest
{
public:
    QuantizedStartAcrossBlocksTest() : juce::UnitTest ("QuantizedStartAcrossBlocks", kCategory) {}

    void runTest() override
    {
        beginTest ("bar boundaries inside irregular blocks");
        Rig r (44100.0);
        r.sizes = { 333, 97, 512, 1, 1000 };
        r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
        r.post (Command::Type::SetTempo, 0, 0, 0, 133.0);
        r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Bar);
        r.post (Command::Type::TransportPlay);
        r.run (333);
        const auto bar = barLenD (r.sr, 133.0);

        const int64_t presses[] = { 12345, 100001, 222222 };
        for (int t = 0; t < 3; ++t)
        {
            r.runTo (presses[t]);
            const auto k = std::ceil ((double) presses[t] / bar);
            const auto expected = (int64_t) std::llround (k * bar);
            r.cycle (t, 0);
            r.runTo (expected + 700);
            expectEquals ((juce::int64) r.anchor (t, 0), (juce::int64) expected);
            expect (r.state (t, 0) == ClipState::Recording);
            // first sample = boundary sample, on the first step of the take's fade-in
            expectEquals (r.sample (t, 0, 0), r.rampAt (expected) * r.fadeIn (0));
            expectEquals (r.sample (t, 0, 100), r.rampAt (expected + 100) * r.fadeIn (100));
            expectEquals (r.sample (t, 0, r.declick()), r.rampAt (expected + r.declick()));
            expectEquals (r.sample (t, 0, 699), r.rampAt (expected + 699));
        }

        beginTest ("beat quantize");
        r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Beat);
        const auto beat = bar / 4.0;
        r.runTo (400000);
        r.cycle (3, 0);
        const auto expectedBeat = (int64_t) std::llround (std::ceil (400000.0 / beat) * beat);
        r.runTo (expectedBeat + 50);
        expectEquals ((juce::int64) r.anchor (3, 0), (juce::int64) expectedBeat);

        beginTest ("loop quantize uses the master loop");
        r.post (Command::Type::SetGridSize, 8, 8);
        r.cycle (0, 0); // ends the first recording -> master loop (whole bars)
        r.runTo (r.pos() + (int64_t) bar + 10);
        expect (r.state (0, 0) == ClipState::Playing);
        const auto master = r.engine->transport().masterLength.load();
        const auto masterBars = std::llround ((double) master / bar);
        expect (masterBars >= 1);
        expectEquals ((juce::int64) master, (juce::int64) std::llround ((double) masterBars * bar));
        r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Loop);
        r.runTo (r.pos() + 5000);
        const auto expectedLoop = (int64_t) std::llround (std::ceil ((double) r.pos() / (double) master) * (double) master);
        r.cycle (4, 0);
        r.runTo (expectedLoop + 10);
        expectEquals ((juce::int64) r.anchor (4, 0), (juce::int64) expectedLoop);
        expectEquals (r.callbackAllocations, 0LL);
    }
};

//==============================================================================
namespace
{
/** Record a free-mode master loop of length n on (0,0) with quantize off. */
void recordMaster (Rig& r, int64_t n)
{
    r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
    r.cycle (0, 0);
    r.run (1);
    r.runTo (n);
    r.cycle (0, 0);
    r.run (1);
    r.run (2000); // latency tail, and the fold over the seam
}

float dubSource (int64_t clock) { return (float) (500000 + clock % 13); }

/** Overdub from transport position s for d samples; returns expected clip after the layer: every
    sample of the input added where it was played, the layer fading in over its first 5 ms and
    out over the 5 ms after the closing press (Rig::fadeIn, Rig::fadeOut). */
std::vector<float> overdubAndExpect (Rig& r, const std::vector<float>& before, int64_t s, int64_t d, int64_t latency)
{
    auto expected = before;
    const auto n = (int64_t) before.size();
    const auto anchor = r.anchor (0, 0);
    r.source = [] (int64_t clock, int) { return dubSource (clock); };
    r.runTo (s);
    r.cycle (0, 0);
    r.run (1);
    r.runTo (s + d);
    r.cycle (0, 0);
    r.run (1);
    r.run (latency + 600);

    const auto fade = r.fadeLength (n);
    for (auto p = s + latency; p < s + d + latency + fade; ++p)
    {
        auto w = (p - latency - anchor) % n;
        if (w < 0) w += n;
        const auto k = p - (s + latency);
        expected[(size_t) w] += dubSource (r.clockAt (p)) * (r.fadeIn (k) * Rig::fadeOut (k - d, fade));
    }
    r.source = [] (int64_t clock, int) { return (float) (clock + 1); };
    return expected;
}

int64_t nextPhase (const Rig& r, int64_t phase, int64_t n)
{
    const auto a = r.anchor (0, 0);
    auto p = a + ((r.pos() - a) / n + 1) * n + phase;
    return p;
}
} // namespace

class OverdubSumWraparoundTest : public juce::UnitTest
{
public:
    OverdubSumWraparoundTest() : juce::UnitTest ("OverdubSumWraparound", kCategory) {}

    void runTest() override
    {
        for (int latency : { 0, 90 })
        {
            beginTest ("overdub across the loop end, latency " + juce::String (latency));
            Rig r;
            r.sizes = { 100, 37, 256 };
            r.post (Command::Type::SetDeviceLatency, 0, 0, latency / 2, 0.0, latency - latency / 2);
            const int64_t n = 4800;
            recordMaster (r, n);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) n);

            const auto orig = r.copyClip (0, 0);
            const auto s = nextPhase (r, n - 1000, n);
            const auto expected = overdubAndExpect (r, orig, s, 2500, latency);
            expect (r.state (0, 0) == ClipState::Playing);

            const auto got = r.copyClip (0, 0);
            int mismatches = 0;
            for (size_t i = 0; i < got.size(); ++i)
                if (! Rig::same (got[i], expected[i]))
                    ++mismatches;
            expectEquals (mismatches, 0);
            expect (got[(size_t) (n - 1)] != orig[(size_t) (n - 1)]);  // end of loop was dubbed
            expect (got[100] != orig[100]);                            // ...and wrapped to the start
            expect (got[2000] == orig[2000]);                          // untouched middle
            // its edges, to the sample: 5 ms in from the press, 5 ms out after the closing press
            const auto fade = r.declick();
            const auto first = (size_t) (n - 1000), last = (size_t) (1500 + fade - 1);
            expect (got[first - 1] == orig[first - 1] && got[last + 1] == orig[last + 1]);
            // (the overdubbed signal is 500000 .. 500012)
            expectWithinAbsoluteError (got[first] - orig[first], 500006.0f / (float) (fade + 1), 0.05f, "the layer starts on the first step of its fade-in");
            expectWithinAbsoluteError (got[last] - orig[last], 500006.0f / (float) (fade + 1), 0.05f, "and ends on the last step of its fade-out");
            expect (got[1499] - orig[1499] >= 500000.0f && got[first + (size_t) fade] - orig[first + (size_t) fade] >= 500000.0f, "between them: all of it");
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("an overdub pressed again inside its fade-out goes on as the same layer, rising from the gain it had reached");
        {
            Rig r;
            r.sizes = { 100, 37, 256 };
            const int64_t n = 4800;
            recordMaster (r, n);
            const auto orig = r.copyClip (0, 0);
            const auto fade = r.declick();
            r.source = [] (int64_t, int) { return 1000.0f; };   // a steady level: the layer is its gain
            const auto s = nextPhase (r, 1000, n);
            for (const auto press : { s, s + 1000, s + 1100, s + 2000 })   // on, off, on again 100 samples later, off
            {
                r.runTo (press);
                r.cycleNow (0, 0);
            }
            r.run (600);
            expect (r.state (0, 0) == ClipState::Playing);
            expectEquals (r.slot (0, 0).layerCount.load(), 2);
            const auto got = r.copyClip (0, 0);
            int mismatches = 0;
            for (int64_t k = -10; k < 2000 + fade + 10; ++k)
            {
                auto gain = r.fadeIn (k) * Rig::fadeOut (k - 2000, fade);                    // the layer's two ends
                if (k >= 1000 && k < 1100) gain = Rig::fadeOut (k - 1000, fade);            // fading out ...
                if (k >= 1100)             gain = std::min (gain, r.fadeIn (k - 1100 + fade - 101));   // ... and up again from there
                const auto w = (size_t) (1000 + k);
                if (! Rig::same (got[w], orig[w] + 1000.0f * gain))
                    ++mismatches;
            }
            expectEquals (mismatches, 0);
            expectWithinAbsoluteError (got[1000 + 1099] - orig[1000 + 1099], 1000.0f * (float) (fade - 99) / (float) (fade + 1), 0.01f);
            expectWithinAbsoluteError (got[1000 + 1100] - orig[1000 + 1100], 1000.0f * (float) (fade - 100) / (float) (fade + 1), 0.01f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("an overdub started with the closing press: the take's end fades out into the loop start as the overdub fades in, the input once");
        {
            Rig r;
            r.sizes = { 100, 37, 256 };
            const int64_t n = 4800;
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.cycle (0, 0);
            r.run (1);
            r.runTo (n);
            r.cycle (0, 0);                              // closes the take ...
            r.post (Command::Type::Overdub, 0, 0);       // ... and overdubs from the same sample
            r.run (1);
            expect (r.state (0, 0) == ClipState::Overdubbing);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) n);
            r.runTo (n + 2000);
            r.cycleNow (0, 0);
            r.run (600);
            expectEquals (r.slot (0, 0).layerCount.load(), 2);
            const auto fade = r.declick();
            const auto got = r.copyClip (0, 0);
            const auto played = [&] (int64_t i) { return r.rampAt (i); };
            int mismatches = 0, split = 0;
            for (int64_t w = 0; w < n; ++w)
            {
                const auto take = r.takeSample (w, n, played);                                        // with its end folded in
                const auto layer = r.rampAt (n + w) * (r.fadeIn (w) * Rig::fadeOut (w - 2000, fade));  // the overdub
                if (! Rig::same (got[(size_t) w], take + layer))
                    ++mismatches;
                // what was played after the press is in the loop once, at full level: not twice, not dipped
                if (w < 2000 && ! Rig::same (got[(size_t) w] - r.rampAt (w) * r.fadeIn (w), r.rampAt (n + w)))
                    ++split;
            }
            expectEquals (mismatches, 0);
            expectEquals (split, 0);
            r.post (Command::Type::Undo, 0, 0);
            r.run (64 + 300);
            expectEquals (r.slot (0, 0).layerCount.load(), 1);
            const auto undone = r.copyClip (0, 0);
            mismatches = 0;
            for (int64_t w = 0; w < n; ++w)
                if (! Rig::same (undone[(size_t) w], r.takeSample (w, n, played)))
                    ++mismatches;
            expectEquals (mismatches, 0, "undo leaves the take, its seam whole");
            expectEquals (r.callbackAllocations, 0LL);
        }
    }
};

//==============================================================================
class UndoRedoLayerTest : public juce::UnitTest
{
public:
    UndoRedoLayerTest() : juce::UnitTest ("UndoRedoLayer", kCategory) {}

    void runTest() override
    {
        beginTest ("partial layer (region swap)");
        Rig r;
        r.sizes = { 64, 300 };
        const int64_t n = 4800;
        recordMaster (r, n);
        const auto orig = r.copyClip (0, 0);
        expect (! r.slot (0, 0).canUndo.load());
        expectEquals (r.slot (0, 0).layerCount.load(), 1);

        // (the layer runs over the loop end, and so does its fade-out: 3000 .. 4800, 0 .. 700 + 5 ms)
        const auto dub1 = overdubAndExpect (r, orig, nextPhase (r, 3000, n), 2500, 0);
        expect (Rig::same (r.copyClip (0, 0), dub1));
        const auto layered = r.copyClip (0, 0);
        expect (r.slot (0, 0).canUndo.load());
        expectEquals (r.slot (0, 0).layerCount.load(), 2);

        r.post (Command::Type::Undo, 0, 0);
        r.run (64 + 300);   // undo is rebuilt by service(), installed at the next block
        expect (r.copyClip (0, 0) == orig);
        expect (r.slot (0, 0).canRedo.load());
        expect (! r.slot (0, 0).canUndo.load());
        expectEquals (r.slot (0, 0).layerCount.load(), 1);

        r.post (Command::Type::Redo, 0, 0);
        r.run (64 + 300);
        expect (r.copyClip (0, 0) == layered);   // every sample back, the faded ends included
        expectEquals (r.slot (0, 0).layerCount.load(), 2);

        beginTest ("full layer longer than the loop (pointer swap)");
        const auto dub2 = overdubAndExpect (r, layered, nextPhase (r, 123, n), 2 * n + 777, 0);
        expect (Rig::same (r.copyClip (0, 0), dub2));
        const auto layered2 = r.copyClip (0, 0);
        expectEquals (r.slot (0, 0).layerCount.load(), 3);
        r.post (Command::Type::Undo, 0, 0);
        r.run (64);
        expect (r.copyClip (0, 0) == layered);
        expectEquals (r.slot (0, 0).layerCount.load(), 2);
        r.post (Command::Type::Redo, 0, 0);
        r.run (64);
        expect (r.copyClip (0, 0) == layered2);
        expectEquals (r.slot (0, 0).layerCount.load(), 3);

        beginTest ("undo while overdubbing stops the overdub");
        r.source = [] (int64_t clock, int) { return dubSource (clock); };
        r.cycle (0, 0);
        r.run (1);
        r.run (1000);
        expect (r.state (0, 0) == ClipState::Overdubbing);
        expectEquals (r.slot (0, 0).layerCount.load(), 4);
        r.post (Command::Type::Undo, 0, 0);
        r.run (64);
        expect (r.state (0, 0) == ClipState::Playing);
        // the layer ends on its 5 ms fade first (so a redo brings back a layer with an end), then goes
        expect (r.slot (0, 0).undoPending.load());
        expectEquals (r.slot (0, 0).layerCount.load(), 4);
        r.run (2000);
        expect (r.copyClip (0, 0) == layered2);
        expectEquals (r.slot (0, 0).layerCount.load(), 3);
        expect (r.slot (0, 0).canRedo.load() && ! r.slot (0, 0).undoPending.load());

        beginTest ("overdub counts one layer when samples arrive, including a resumed tail");
        r.post (Command::Type::SetDeviceLatency, 0, 0, 24, 0, 16);
        r.cycle (0, 0);
        r.run (8);
        expectEquals (r.slot (0, 0).layerCount.load(), 3);
        r.cycle (0, 0);
        r.run (8);
        r.cycle (0, 0);
        r.run (64);
        expectEquals (r.slot (0, 0).layerCount.load(), 4);
        r.cycle (0, 0);
        r.run (64);
        expectEquals (r.slot (0, 0).layerCount.load(), 4);

        beginTest ("copy, move and length edits preserve the count");
        // the overdub closed 64 samples ago: its last input (latency 40) and its fade-out are still
        // being written, and a clip is never copied while it is written
        expect (r.slot (0, 0).capturing.load());
        expect (! r.engine->copyClip (0, 0, 1, 1));
        r.run (40 + r.declick());
        expect (! r.slot (0, 0).capturing.load());
        expect (r.engine->copyClip (0, 0, 1, 1));
        r.run (64);
        expectEquals (r.slot (1, 1).layerCount.load(), 4);
        expect (r.engine->moveClip (1, 1, 2, 2));
        r.run (64);
        expectEquals (r.slot (1, 1).layerCount.load(), 0);
        expectEquals (r.slot (2, 2).layerCount.load(), 4);
        expect (r.engine->doubleClipLength (2, 2));
        r.run (64);
        expectEquals (r.slot (2, 2).layerCount.load(), 4);
        r.post (Command::Type::Halve, 2, 2);
        r.run (64);
        expectEquals (r.slot (2, 2).layerCount.load(), 4);
        expectEquals (r.callbackAllocations, 0LL);
    }
};

//==============================================================================
class SceneLaunchTest : public juce::UnitTest
{
public:
    SceneLaunchTest() : juce::UnitTest ("SceneLaunch", kCategory) {}

    void runTest() override
    {
        beginTest ("launch scene 1 starts its clips on the grid");
        Rig r;
        r.sizes = { 128 };
        for (int t = 0; t < kMaxTracks; ++t)
            r.engine->trackParams (t).monitor.store (false);
        r.engine->trackParams (1).outputChannel.store (2); // Keep the timing-only clip on a separate mix.
        r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
        r.post (Command::Type::SetTempo, 0, 0, 0, 120.0);
        r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Bar);

        const int64_t len = 48000;
        std::vector<float> ramp ((size_t) len), twos ((size_t) len, 2.0f), zeros ((size_t) len, 0.0f);
        for (int64_t i = 0; i < len; ++i)
            ramp[(size_t) i] = (float) (i + 1);
        const float* pr[1] = { ramp.data() };
        const float* p2[1] = { twos.data() };
        const float* pz[1] = { zeros.data() };
        expect (r.engine->installClip (0, 0, pr, 1, len));
        expect (r.engine->installClip (0, 1, p2, 1, len));
        expect (r.engine->installClip (1, 0, pz, 1, len));
        r.run (1024);   // also lets the monitor fade-out (8 ms) finish
        expect (r.state (0, 0) == ClipState::Stopped);

        r.post (Command::Type::LaunchScene, 0, 0);
        const auto blockStart = r.pos();
        r.block (128);
        expect (r.state (0, 0) == ClipState::Playing);
        expect (r.state (1, 0) == ClipState::Playing);
        expectEquals ((juce::int64) r.anchor (0, 0), (juce::int64) blockStart);
        // sample-accurate playback: output = clip[(pos - anchor) % len], rising over its first 5 ms
        const auto fade = r.declick();
        const auto clipAt = [&] (int64_t p) { return ramp[(size_t) ((p - r.anchor (0, 0)) % len)]; };
        for (int i = 0; i < 128; ++i)
            expectEquals (r.out[0][(size_t) i], clipAt (blockStart + i) * r.playFadeIn (i));
        r.block (128);
        for (int i = 0; i < 128; ++i)
            expectEquals (r.out[0][(size_t) i], clipAt (blockStart + 128 + i) * r.playFadeIn (128 + i));
        expect (r.playFadeIn (fade - 2) < 1.0f);
        expectEquals (r.playFadeIn (fade), 1.0f);
        r.block (128);   // from 5 ms on: the clip as it is
        for (int i = 0; i < 128; ++i)
            expectEquals (r.out[0][(size_t) i], clipAt (blockStart + 256 + i));

        beginTest ("a loop that plays on is never faded: every sample as it is, through its wrap");
        r.runTo (blockStart + len - 64);
        r.block (128);
        for (int i = 0; i < 128; ++i)
            expectEquals (r.out[0][(size_t) i], i < 64 ? (float) (len - 63 + i) : (float) (i - 63));
        r.runTo (blockStart + 2 * len - 64);
        r.block (128);
        for (int i = 0; i < 128; ++i)
            expectEquals (r.out[0][(size_t) i], clipAt (blockStart + 2 * len - 64 + i));

        beginTest ("launch scene 2 stops all of scene 1 at the bar");
        r.post (Command::Type::LaunchScene, 0, 1);
        r.run (128);
        expect (r.slot (0, 1).getPending() == Pending::Play);
        expect (r.state (0, 0) == ClipState::Playing);
        r.runTo (2 * 96000);
        expect (r.state (0, 1) == ClipState::Playing);
        expectEquals ((juce::int64) r.anchor (0, 1), (juce::int64) (2 * 96000));
        expect (r.state (0, 0) == ClipState::Stopped);
        expect (r.state (1, 0) == ClipState::Stopped); // track 2 has no clip in scene 2
        expectEquals (r.engine->transport().activeScene.load(), 1);
        // a 5 ms crossfade: scene 2's loop rises as scene 1's fades out from where it would have gone on
        for (int64_t at = 0; at < 384; at += 128)
        {
            r.block (128);
            for (int i = 0; i < 128; ++i)
            {
                const auto k = at + i;
                const auto was = ramp[(size_t) ((2 * 96000 + k - blockStart) % len)];
                expect (Rig::same (r.out[0][(size_t) i], 2.0f * r.playFadeIn (k) + was * r.playFadeOut (k)),
                        "crossfade, sample " + juce::String (k));
            }
        }
        for (const auto k : { (int64_t) 0, fade / 2, fade - 1, fade })
            expectWithinAbsoluteError (r.playFadeIn (k) + r.playFadeOut (k), 1.0f, 2.0e-6f);   // complements
        expectEquals (r.playFadeOut (fade - 1), 0.0f);
        expectEquals (r.out[0][127], 2.0f);   // after it: scene 2 only

        beginTest ("launching a single clip takes over without starting its neighbours");
        r.post (Command::Type::Launch, 0, 0);
        r.runTo (3 * 96000);
        expect (r.state (0, 0) == ClipState::Playing);
        expect (r.state (1, 0) == ClipState::Stopped);
        expect (r.state (0, 1) == ClipState::Stopped);

        beginTest ("stop all");
        r.post (Command::Type::StopAll);
        r.run (128);
        expect (r.state (0, 0) == ClipState::Stopped);
        expect (r.state (1, 0) == ClipState::Stopped);
        expect (! r.engine->transport().running.load());
        expectEquals (r.callbackAllocations, 0LL);

        for (const auto immediate : { false, true })
        {
            beginTest (immediate ? "Free mode, scene switch Immediately: another scene takes over on the press"
                                 : "Free mode, scene switch At the end of the loop: the playing scene finishes its loop first");
            Rig f;
            for (int t = 0; t < kMaxTracks; ++t)
                f.engine->trackParams (t).monitor.store (false);
            f.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Free);
            f.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            f.engine->setSceneSwitch (immediate ? SceneSwitch::Immediate : SceneSwitch::LoopEnd);
            const int64_t loop = 48000;
            std::vector<float> ones ((size_t) loop, 1.0f), twos2 ((size_t) loop, 2.0f);
            const float* p1[1] = { ones.data() };
            const float* pt[1] = { twos2.data() };
            expect (f.engine->installClip (0, 0, p1, 1, loop));
            expect (f.engine->installClip (0, 1, pt, 1, loop));
            f.run (1024);
            f.post (Command::Type::LaunchScene, 0, 0);
            f.run (20000);
            expect (f.state (0, 0) == ClipState::Playing);
            f.post (Command::Type::LaunchScene, 0, 1);
            f.run (256);
            if (immediate)
            {
                expect (f.state (0, 1) == ClipState::Playing);
                expect (f.state (0, 0) == ClipState::Stopped);
            }
            else
            {
                expect (f.state (0, 0) == ClipState::Playing);
                expect (f.slot (0, 1).getPending() == Pending::Play);
                f.run ((int) loop);
                expect (f.state (0, 1) == ClipState::Playing);
                expect (f.state (0, 0) == ClipState::Stopped);
            }
            expectEquals (f.callbackAllocations, 0LL);
        }

        beginTest ("arming another scene stops every track before a quantized start, cancelling stale arms and launches");
        {
            Rig f (1000, 8.0);
            f.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
            f.post (Command::Type::SetTempo, 0, 0, 0, 120.0);
            f.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Bar);
            std::vector<float> samples (2000, 0.125f);
            const float* data[] { samples.data() };
            for (int track : { 0, 1 })
                expect (f.engine->installClip (track, 0, data, 1, 2000));
            expect (f.engine->installClip (0, 1, data, 1, 2000));
            f.post (Command::Type::LaunchScene, 0, 0);
            f.run (100);
            f.cycleNow (1, 0);
            f.cycleNow (2, 0);
            expect (f.state (1, 0) == ClipState::Overdubbing);
            expect (f.state (2, 0) == ClipState::ArmedRecord);
            f.post (Command::Type::LaunchScene, 0, 1);
            f.run (10);
            expect (f.slot (0, 1).getPending() == Pending::Play);
            f.cycleNow (3, 2);
            expect (f.state (3, 2) == ClipState::ArmedRecord);
            expectEquals (f.engine->transport().activeScene.load(), 2);
            expectEquals (f.engine->transport().selectedScene.load(), 2);
            expect (f.state (0, 0) == ClipState::Stopped && f.state (1, 0) == ClipState::Stopped);
            expect (f.state (2, 0) == ClipState::Empty && f.slot (0, 1).getPending() == Pending::None);
            f.cycleNow (1, 2);
            f.runTo (2100);
            expect (f.state (3, 2) == ClipState::Recording && f.state (1, 2) == ClipState::Recording);
            expect (f.state (0, 1) == ClipState::Stopped && f.state (2, 0) == ClipState::Empty);
            expectEquals (f.callbackAllocations, 0LL);
        }

        beginTest ("the last queued scene wins regardless of track order, then a single clip can take over");
        {
            Rig f (1000, 4.0);
            std::vector<float> samples (400, 0.125f);
            const float* data[] { samples.data() };
            expect (f.engine->installClip (0, 0, data, 1, 400));
            expect (f.engine->installClip (1, 1, data, 1, 400));
            for (int track : { 2, 3 })
                expect (f.engine->installClip (track, 2, data, 1, 400));
            f.post (Command::Type::LaunchScene, 0, 0);
            f.run (100);
            f.post (Command::Type::LaunchScene, 0, 1);
            f.post (Command::Type::LaunchScene, 0, 2);
            f.run (1);
            expect (f.slot (1, 1).getPending() == Pending::None);
            expect (f.state (0, 0) == ClipState::Playing);
            f.runTo (401);
            expect (f.state (0, 0) == ClipState::Stopped && f.state (1, 1) == ClipState::Stopped);
            expect (f.state (2, 2) == ClipState::Playing && f.state (3, 2) == ClipState::Playing);
            f.engine->setSceneSwitch (SceneSwitch::Immediate);
            f.post (Command::Type::Launch, 1, 1);
            f.block (1);
            expect (f.state (1, 1) == ClipState::Playing);
            expect (f.state (2, 2) == ClipState::Stopped && f.state (3, 2) == ClipState::Stopped);
            f.cycleNow (0, 1);
            f.run (150);
            f.cycleNow (2, 3);
            expect (f.state (1, 1) == ClipState::Stopped && f.state (0, 1) == ClipState::Stopped);
            expect (f.length (0, 1) > 0 && f.state (2, 3) == ClipState::Recording);
            expectEquals (f.callbackAllocations, 0LL);
        }

        beginTest ("the scene switch setting round-trips through the app settings (default: end of the loop)");
        {
            AppSettings defaults;
            expect (defaults.sceneSwitch == SceneSwitch::LoopEnd);
            AppSettings saved;
            saved.sceneSwitch = SceneSwitch::Immediate;
            const auto file = juce::File::createTempFile (".json");
            expect (saved.save (file));
            AppSettings loaded;
            expect (loaded.load (file));
            file.deleteFile();
            expect (loaded.sceneSwitch == SceneSwitch::Immediate);
        }
    }
};

//==============================================================================
class LatencyCompensationTest : public juce::UnitTest
{
public:
    LatencyCompensationTest() : juce::UnitTest ("LatencyCompensation", kCategory) {}

    void runTest() override
    {
        beginTest ("record shifted by input + output latency + calibration");
        {
            Rig r;
            r.sizes = { 64, 13 };
            r.post (Command::Type::SetDeviceLatency, 0, 0, 37, 0.0, 53);
            r.post (Command::Type::SetCalibration, 0, 0, 0, 1.0); // 1 ms = 48 samples
            r.run (64);
            expectEquals ((juce::int64) r.engine->transport().latencySamples.load(), (juce::int64) 138);

            r.cycle (0, 0);
            r.run (1);
            r.runTo (48000);
            r.cycle (0, 0);
            r.run (1);
            expect (r.state (0, 0) == ClipState::Playing);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) 48000);
            expect (r.slot (0, 0).capturing.load()); // tail still being captured
            r.run (500);
            expect (! r.slot (0, 0).capturing.load());

            // every sample where it was played (138 samples before it arrived); the take's 5 ms
            // fade-in and the fold of what was played just past its end sit there too
            const auto clip = r.copyClip (0, 0);
            const auto played = [&] (int64_t i) { return r.rampAt (r.anchor (0, 0) + 138 + i); };
            int bad = 0, unfaded = 0;
            for (int64_t w = 0; w < 48000; ++w)
            {
                if (! Rig::same (clip[(size_t) w], r.takeSample (w, 48000, played)))
                    ++bad;
                if (w >= r.declick() && clip[(size_t) w] != played (w))
                    ++unfaded;
            }
            expectEquals (bad, 0);
            expectEquals (unfaded, 0);
            expect (Rig::same (clip[0], played (0) / (float) (r.declick() + 1)
                                        + played (48000) * (float) r.declick() / (float) (r.declick() + 1)));
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("negative calibration clamps at zero");
        {
            Rig r;
            r.post (Command::Type::SetDeviceLatency, 0, 0, 40, 0.0, 50);
            r.post (Command::Type::SetCalibration, 0, 0, 0, -10.0);
            r.run (64);
            expectEquals ((juce::int64) r.engine->transport().latencySamples.load(), (juce::int64) 0);
        }
    }
};

//==============================================================================
namespace
{
struct TestChain final : InputProcessor
{
    TestChain (int lat, float g, bool* destroyedFlag) : latency (lat), gain (g), destroyed (destroyedFlag) {}
    ~TestChain() override { if (destroyed != nullptr) *destroyed = true; }
    void prepare (double, int) override {}
    void process (float* const* ch, int numCh, int n) noexcept override
    {
        for (int c = 0; c < numCh; ++c)
            for (int i = 0; i < n; ++i)
                ch[c][i] *= gain;
    }
    int latencySamples() const noexcept override { return latency; }

    int latency;
    float gain;
    bool* destroyed;
};

/** A chain that really delays by the latency it reports (a lookahead effect). */
struct DelayChain final : InputProcessor
{
    explicit DelayChain (int samples) : delay (samples), line ((size_t) samples * 2, 0.0f) {}
    void prepare (double, int) override {}
    void process (float* const* ch, int numCh, int n) noexcept override
    {
        for (int i = 0; i < n; ++i)
        {
            for (int c = 0; c < std::min (numCh, 2); ++c)
            {
                auto& held = line[(size_t) (2 * at + c)];
                std::swap (held, ch[c][i]);
            }
            at = (at + 1) % delay;
        }
    }
    int latencySamples() const noexcept override { return delay; }

    int delay;
    std::vector<float> line;
    int at = 0;
};
} // namespace

class InputFxHookTest : public juce::UnitTest
{
public:
    InputFxHookTest() : juce::UnitTest ("InputFxHook", kCategory) {}

    void runTest() override
    {
        // docs/INPUT-FX.md: the looper has one chain, on the board input and before the looper.
        // Audio tracks record its output and have no chain of their own; instrument tracks
        // keep theirs.
        beginTest ("an audio track never runs a track chain: its take is its input, device latency only");
        {
            bool destroyed = false;
            Rig r (48000.0, 5.0, 0, 1);
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.engine->setTrackChain (0, std::make_unique<TestChain> (25, 2.0f, &destroyed));
            r.engine->trackParams (0).monitor.store (false);
            r.block (64);
            expectEquals (r.engine->boardLatencySamples(), 0);
            r.cycle (0, 0);
            r.run (1);
            r.runTo (4800);
            r.cycle (0, 0);
            r.run (600);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) 4800);
            const auto played = [&] (int64_t i) { return r.rampAt (r.anchor (0, 0) + i); };
            int differences = 0;
            for (int64_t sample = 0; sample < 4800; ++sample)
                if (! Rig::same (r.sample (0, 0, sample), r.takeSample (sample, 4800, played))
                     || (sample >= r.declick() && r.sample (0, 0, sample) != played (sample)))
                    ++differences;
            expectEquals (differences, 0);

            beginTest ("chain swap releases the old chain on the message thread");
            r.engine->setTrackChain (0, nullptr);
            expect (! destroyed);
            r.block (64);
            r.block (64);
            r.block (64);
            expect (destroyed);
            expect (r.engine->getTrackChain (0) == nullptr);

            bool inputDestroyed = false;
            r.engine->setInputChain (std::make_unique<TestChain> (0, 1.0f, &inputDestroyed));
            r.block (64);
            expect (r.engine->getInputChain() != nullptr);
            r.engine->setInputChain (nullptr);
            expect (! inputDestroyed);
            for (int i = 0; i < 3; ++i)
                r.block (64);
            expect (inputDestroyed);
            expect (r.engine->getInputChain() == nullptr);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("loops record wet: a board take is the input chain's output, in stereo");
        {
            Rig r (48000.0, 5.0, 0, 2);
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.engine->setInputChain (std::make_unique<TestChain> (0, 2.0f, nullptr));
            r.engine->trackParams (0).monitor.store (false);
            r.engine->setTrackInput (1, 1, false);   // track 2: another input, so not the board's
            r.block (64);
            expect (r.engine->recordsBoardInput (0));
            expect (! r.engine->recordsBoardInput (1));
            r.cycle (0, 0);
            r.cycle (1, 0);
            r.run (1);
            r.runTo (4800);
            r.cycle (0, 0);
            r.cycle (1, 0);
            r.run (600);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) 4800);
            ClipSnapshot wet, dry;
            expect (r.engine->readClip (0, 0, wet) && r.engine->readClip (1, 0, dry));
            expectEquals (wet.channels, 2);
            expectEquals (dry.channels, 1);     // a mono input off the board: as before
            expect (wet.audio->printedFx && dry.audio->printedFx);
            const auto chainOut = [&] (int64_t i) { return 2.0f * r.rampAt (r.anchor (0, 0) + i); };
            const auto other = [&] (int64_t i) { return r.rampAt (r.anchor (1, 0) + i); };
            int differences = 0;
            for (int64_t sample = 0; sample < 4800; ++sample)
            {
                const auto wetSample = r.takeSample (sample, 4800, chainOut);
                if (! Rig::same (r.sample (0, 0, sample, 0), wetSample) || ! Rig::same (r.sample (0, 0, sample, 1), wetSample))
                    ++differences;
                if (! Rig::same (r.sample (1, 0, sample), r.takeSample (sample, 4800, other)))
                    ++differences;   // the other input is recorded as it is
                if (sample >= r.declick() && (r.sample (0, 0, sample, 0) != chainOut (sample) || r.sample (1, 0, sample) != other (sample)))
                    ++differences;
            }
            expectEquals (differences, 0);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("a board take is written earlier by the chain's latency: it stays on the loop grid");
        {
            Rig r (48000.0, 5.0, 0, 1);
            r.sizes = { 64, 13 };
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.post (Command::Type::SetDeviceLatency, 0, 0, 31, 0.0, 49);
            r.post (Command::Type::SetCalibration, 0, 0, 0, 1.0);   // 1 ms = 48 samples
            r.engine->setInputChain (std::make_unique<DelayChain> (25));
            r.engine->trackParams (0).monitor.store (false);
            r.run (128);
            expectEquals ((juce::int64) r.engine->transport().latencySamples.load(), (juce::int64) 128);
            expectEquals (r.engine->boardLatencySamples(), 25);
            r.cycle (0, 0);
            r.run (1);
            r.runTo (4800);
            r.cycle (0, 0);
            r.run (600);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) 4800);
            // The note played on loop position w reaches the engine 128 samples later (device +
            // calibration) and leaves the chain 25 after that: the take holds it at w all the same.
            const auto played = [&] (int64_t i) { return r.rampAt (r.anchor (0, 0) + 128 + i); };
            int differences = 0;
            for (int64_t sample = 0; sample < 4800; ++sample)
                if (! Rig::same (r.sample (0, 0, sample), r.takeSample (sample, 4800, played))
                     || (sample >= r.declick() && r.sample (0, 0, sample) != played (sample)))
                    ++differences;
            expectEquals (differences, 0);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("what is recorded stays: switching or removing the chain afterwards never changes the loop");
        {
            Rig r (48000.0, 5.0, 0, 1);
            r.source = [] (int64_t, int) { return 0.25f; };
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            auto gain = defaultFxSlot (FxType::Gain);
            gain.values[0] = 6.0f;
            auto stack = std::make_unique<MixerFxStack> (FxStackConfig { gain });
            auto* controls = stack.get();
            r.engine->setInputChain (std::move (stack));
            auto& track = r.engine->trackParams (0);
            track.captureFxChanges.store (true);   // an instrument track's switch: nothing to capture here
            track.monitor.store (false);
            r.run (4800);   // the chain settled
            const auto wet = 0.25f * std::pow (10.0f, 0.3f);
            r.cycle (0, 0);
            r.run (1);
            r.runTo (4800);
            r.cycle (0, 0);
            r.block (1024);
            const auto recorded = r.copyClip (0, 0);
            expectEquals ((int) recorded.size(), 4800);
            expect (std::all_of (recorded.begin(), recorded.end(), [wet] (float v) { return std::abs (v - wet) < 0.001f; }));
            ClipSnapshot snapshot;
            expect (r.engine->readClip (0, 0, snapshot));
            expectEquals (snapshot.audio->fxAutomation.count, 0);
            expect (snapshot.audio->printedFx);
            expectWithinAbsoluteError (r.out[0][1023], wet, 0.001f);

            expect (controls->toggleEffect (FxType::Gain));   // the board switches the effect off
            r.block (2048);
            expectWithinAbsoluteError (r.out[0][2047], wet, 0.001f);
            r.engine->setInputChain (nullptr);                // another sound altogether
            track.replayFx.store (false);
            r.block (2048);
            expectWithinAbsoluteError (r.out[0][2047], wet, 0.001f);
            expect (r.copyClip (0, 0) == recorded);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("an audio track's loop plays as it is: neither the input chain nor a track chain touches playback");
        {
            Rig r (48000.0, 5.0, 0, 1);
            r.source = [] (int64_t, int) { return 0.0f; };
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            auto boost = defaultFxSlot (FxType::Gain);
            boost.values[0] = 6.0f;
            r.engine->setInputChain (std::make_unique<MixerFxStack> (FxStackConfig { boost }));
            r.engine->setTrackChain (0, std::make_unique<MixerFxStack> (FxStackConfig { boost }));
            std::array<float, 4096> raw;
            raw.fill (0.25f);
            const float* inputs[] { raw.data() };
            expect (r.engine->installClip (0, 1, inputs, 1, (int64_t) raw.size()));
            r.block (64);
            r.post (Command::Type::Launch, 0, 1);
            r.block (1024);
            expectWithinAbsoluteError (r.out[0][1023], 0.25f, 0.0001f);
            expect (! r.engine->isReplayFrozen (0));
            r.engine->trackParams (0).replayFx.store (false);
            r.block (1024);
            expectWithinAbsoluteError (r.out[0][1023], 0.25f, 0.0001f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("the built-in chain: an Amp that is off delays nothing, so the take is not shifted for it; on, its delay is compensated");
        {
            Rig r (48000.0, 5.0, 0, 1);
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            auto owned = std::make_unique<MixerFxStack> (trackChain());   // the whole chain, every slot off
            auto* chain = owned.get();
            r.engine->setInputChain (std::move (owned));
            r.engine->trackParams (0).monitor.store (false);
            r.run (2048);
            expectGreaterThan (chain->latencySamples(), 0, "the Amp's oversampler has a delay");
            expectEquals (chain->signalLatencySamples(), 0);
            expectEquals (r.engine->boardLatencySamples(), 0);
            r.cycle (0, 0);
            r.run (1);
            r.run (4800);
            r.cycle (0, 0);
            r.run (64);
            expect (r.state (0, 0) == ClipState::Playing);
            r.run (r.declick());   // the fold over the loop seam
            const auto anchor = r.anchor (0, 0);
            const auto length = r.length (0, 0);
            const auto played = [&] (int64_t i) { return r.rampAt (anchor + i); };
            int bad = 0;
            for (int64_t w = 0; w < length; ++w)
            {
                const auto want = r.takeSample (w, length, played);
                if (! Rig::same (r.sample (0, 0, w), want) || ! Rig::same (r.sample (0, 0, w, 1), want)
                     || (w >= r.declick() && r.sample (0, 0, w) != played (w)))
                    ++bad;
            }
            expectEquals (bad, 0, "every sample where it was played, untouched by a chain that is off");

            expect (chain->setEffectBypassed (FxType::Amp, false));
            r.run (2048);
            expectEquals (chain->signalLatencySamples(), chain->latencySamples());
            expectEquals (r.engine->boardLatencySamples(), chain->latencySamples());
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("an instrument track keeps its own FX: a dry take, replayed through its chain, bypassed apart from Live FX");
        {
            Rig r (48000.0, 5.0, 0, 1);
            r.source = [] (int64_t, int) { return 0.0f; };
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            auto gain = defaultFxSlot (FxType::Gain);
            gain.values[0] = 6.0f;
            r.engine->setTrackInstrument (0, std::make_unique<SignalInstrument> (0.25f));
            r.engine->setTrackChain (0, std::make_unique<MixerFxStack> (FxStackConfig { gain }));
            // the input chain is not the instrument's business
            auto cut = defaultFxSlot (FxType::Gain);
            cut.values[0] = -12.0f;
            r.engine->setInputChain (std::make_unique<MixerFxStack> (FxStackConfig { cut }));
            auto& track = r.engine->trackParams (0);
            track.liveFx.store (false);
            r.run (256);
            expect (! r.engine->recordsBoardInput (0));
            r.cycle (0, 0);
            r.run (1);
            r.runTo (4800);
            r.cycle (0, 0);
            r.run (4800 + 256);
            const auto clip = r.copyClip (0, 0);
            expectEquals ((int) clip.size(), 4800);
            // dry: the signal as it is. The take fades in over 5 ms (kLoopDeclickSeconds). No note is
            // struck after it, so what the instrument still sounds is recorded on into the loop start
            // (its tail: a loop less one sample here), ending on its release (kTailReleaseSeconds)
            const auto held = [] (int64_t) { return 0.25f; };
            expect (Rig::same (clip, r.instrumentTake (4800, held)));
            expect (Rig::same (clip[0], 0.25f / 241.0f + 0.25f), "the start: " + juce::String (clip[0]));
            expectEquals (clip[500], 0.5f);    // the take and its tail
            expect (clip[2000] > 0.25f && clip[2000] < 0.5f, "the tail's release");
            expectEquals (clip[4799], 0.25f);  // the take alone: the tail ends a sample short of the loop
            ClipSnapshot snapshot;
            expect (r.engine->readClip (0, 0, snapshot));
            expect (! snapshot.audio->printedFx);
            const auto playedLast = [&] { return clip[(size_t) ((r.pos() - 1 - r.anchor (0, 0)) % 4800)]; };
            track.monitor.store (false);
            r.block (2048);
            expectWithinAbsoluteError (r.out[0][2047], playedLast() * std::pow (10.0f, 0.3f), 0.001f);
            track.replayFx.store (false);
            r.block (2048);
            expectWithinAbsoluteError (r.out[0][2047], playedLast(), 0.001f);
            expect (r.copyClip (0, 0) == clip);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("an instrument's take with a note struck at its end records no tail: its end is folded into its start");
        {
            Rig r (48000.0, 5.0, 0, 1);
            r.source = [] (int64_t, int) { return 0.0f; };
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            auto owned = std::make_unique<SignalInstrument> (0.25f);
            auto* instrument = owned.get();
            r.engine->setTrackInstrument (0, std::move (owned));
            r.run (256);
            r.cycle (0, 0);
            r.run (1);
            r.runTo (4800);
            r.cycle (0, 0);
            instrument->strike();   // the player goes on playing: what sounds now is not the take's ring
            r.run (4800 + 256);
            const auto clip = r.copyClip (0, 0);
            const auto held = [] (int64_t) { return 0.25f; };
            int bad = 0;
            for (int64_t w = 0; w < 4800; ++w)
                if (! Rig::same (clip[(size_t) w], r.takeSample (w, 4800, held)))
                    ++bad;
            expectEquals (bad, 0);
            expect (std::all_of (clip.begin(), clip.end(), [] (float value) { return std::abs (value - 0.25f) < 1.0e-6f; }),
                    "one level through the seam");
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("a note struck before the transport stopped is no new note for the next take: a sound held on still gets its tail");
        {
            Rig r (48000.0, 5.0, 0, 1);
            r.source = [] (int64_t, int) { return 0.0f; };
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            auto owned = std::make_unique<SignalInstrument> (0.25f);
            auto* instrument = owned.get();
            r.engine->setTrackInstrument (0, std::move (owned));
            r.run (256);
            r.cycle (0, 0);
            r.run (1);
            r.runTo (20000);
            instrument->strike();            // a chord, late in a first take ...
            r.runTo (24000);
            r.cycle (0, 0);
            r.run (64);
            r.post (Command::Type::StopAll);
            r.run (600);
            expect (! r.engine->transport().running.load());
            r.post (Command::Type::Clear, 0, 0);
            r.run (64);
            r.cycle (0, 0);                  // ... still held when a shorter take of it starts from 0
            r.run (1);
            r.runTo (4800);
            r.cycle (0, 0);
            r.run (4800 + 256);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) 4800);
            const auto clip = r.copyClip (0, 0);
            expect (Rig::same (clip, r.instrumentTake (4800, [] (int64_t) { return 0.25f; })), "the take, its tail and the release");
            expectEquals (clip[500], 0.5f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("an instrument track's new take saves FX moves but never prints them into its audio");
        {
            Rig r (48000.0, 5.0, 0, 1);
            r.source = [] (int64_t, int) { return 0.0f; };
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.post (Command::Type::SetDeviceLatency, 0, 0, 31, 0.0, 49);
            auto gain = defaultFxSlot (FxType::Gain);
            gain.values[0] = 6.0f;
            auto stack = std::make_unique<MixerFxStack> (FxStackConfig { gain });
            auto* controls = stack.get();
            r.engine->setTrackInstrument (0, std::make_unique<SignalInstrument> (0.25f));
            r.engine->setTrackChain (0, std::move (stack));
            auto& track = r.engine->trackParams (0);
            track.captureFxChanges.store (true);
            track.monitor.store (false);
            r.run (256);
            r.cycle (0, 0);
            r.run (1);
            r.runTo (2400);
            expect (controls->toggleEffect (FxType::Gain));
            r.runTo (4800);
            r.cycle (0, 0);
            r.block (1024);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) 4800);
            ClipSnapshot recorded;
            const auto read = r.engine->readClip (0, 0, recorded);
            expect (read);
            if (read)
            {
                expectEquals (recorded.audio->fxAutomation.count, 2);
                // an instrument has no input path: the move is placed by the output latency only
                expectEquals ((juce::int64) recorded.audio->fxAutomation.points[1].sample, (juce::int64) (2400 - 49));
            }
            // (the first pass: the tail is recorded behind the playhead, the loop plays the take alone)
            expectWithinAbsoluteError (r.out[0][1023], 0.25f * std::pow (10.0f, 0.3f), 0.001f);
            r.engine->setTrackChain (0, nullptr);
            r.block (2048);
            expectWithinAbsoluteError (r.out[0][2047], 0.25f, 0.001f);
            r.runTo (9600);
            r.block (1024);
            // dry: the signal as it is, every sample. The take fades in over 5 ms; what the instrument
            // still sounds is recorded on into the loop start (the tail, a loop less one sample here,
            // placed by the output latency like the take) and ends on its release (kTailReleaseSeconds)
            const auto clip = r.copyClip (0, 0);
            const auto expected = r.instrumentTake (4800, [] (int64_t) { return 0.25f; });
            expectEquals ((int) clip.size(), 4800);
            int bad = 0;
            for (size_t w = 0; w < expected.size(); ++w)
                if (! Rig::same (clip[w], expected[w]))
                    ++bad;
            expectEquals (bad, 0);
            for (const size_t w : { (size_t) 0, (size_t) 100, (size_t) 239 })
                expect (Rig::same (clip[w], 0.25f * (float) (w + 1) / 241.0f + 0.25f), "fade-in and tail, sample " + juce::String ((int) w));
            expectEquals (clip[240], 0.5f);
            expectEquals (clip[958], 0.5f);    // the last sample before the tail's release (4799 - 3840 - 1)
            {
                const auto x = 1920.0f / 3840.0f;   // half way through the release: the tail at half its level
                expect (Rig::same (clip[4798 - 1920], 0.25f + 0.25f - 0.25f * (1.0f - x * x * (3.0f - 2.0f * x))));
                expectWithinAbsoluteError (clip[4798 - 1920], 0.375f, 1.0e-6f);
            }
            expectEquals (clip[4798], 0.25f);  // the tail's last sample: released to nothing
            expectEquals (clip[4799], 0.25f);  // the take alone
            expectWithinAbsoluteError (r.out[0][1023], expected[1023] * std::pow (10.0f, 0.3f), 0.001f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("an instrument taken off a track fades out on the monitor and is never recorded into the audio take that follows");
        {
            Rig r (48000.0, 5.0, 0, 1);
            r.source = [] (int64_t, int) { return 0.0f; };   // a silent input: only the instrument sounds
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.engine->setTrackInstrument (0, std::make_unique<SignalInstrument> (0.5f));
            r.run (4800);
            r.block (64);
            const auto before = r.out[0][63];
            expect (before > 0.01f);
            // back to an audio input, and a take started at once: it records the board input
            r.engine->setTrackInstrument (0, nullptr);
            r.cycle (0, 0);
            r.block (64);
            expect (r.engine->recordsBoardInput (0));
            expect (r.out[0][0] > 0.5f * before && r.out[0][0] <= before, "the instrument is not cut: " + juce::String (r.out[0][0]) + " after " + juce::String (before));
            expect (r.out[0][63] < r.out[0][0]);
            r.run (2400);
            r.block (64);
            expectEquals (r.out[0][63], 0.0f);   // 10 ms later it is gone (Engine::kInstrumentFadeSeconds)
            r.cycle (0, 0);
            r.block (1024);
            const auto clip = r.copyClip (0, 0);
            expect (! clip.empty());
            expect (std::all_of (clip.begin(), clip.end(), [] (float value) { return value == 0.0f; }), "the take holds its input only");
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("an instrument taken off a track fades out from the level and the side it had (fader down, panned left)");
        {
            Rig r (48000.0, 5.0, 0, 1);
            r.source = [] (int64_t, int) { return 0.0f; };
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.engine->setTrackInstrument (0, std::make_unique<SignalInstrument> (0.5f));
            r.engine->trackParams (0).volume.store (0.25f);
            r.engine->trackParams (0).pan.store (-1.0f);
            r.run (9600);
            r.block (64);
            const auto before = r.out[0][63];
            expect (before > 0.01f);
            expect (std::abs (r.out[1][63]) < 1.0e-5f);
            r.engine->setTrackInstrument (0, nullptr);
            r.block (64);
            float loudest = 0.0f, right = 0.0f;
            for (int i = 0; i < 64; ++i)
            {
                loudest = std::max (loudest, std::abs (r.out[0][(size_t) i]));
                right = std::max (right, std::abs (r.out[1][(size_t) i]));
            }
            expect (r.out[0][0] > 0.5f * before, "not cut: " + juce::String (r.out[0][0]) + " after " + juce::String (before));
            expect (loudest <= before * 1.001f, "never louder than it was: " + juce::String (loudest) + " after " + juce::String (before));
            expect (right < 1.0e-5f, "it stays on its side: " + juce::String (right));
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("monitoring: the input chain is heard once, whatever track is selected");
        {
            Rig m;
            m.source = [] (int64_t, int) { return 0.25f; };
            m.block (64);
            expectEquals (m.out[0][10], 0.25f);          // track 1 selected, all tracks monitor input 1
            m.engine->setInputChain (std::make_unique<TestChain> (0, 2.0f, nullptr));
            bool d = false;
            m.engine->setTrackChain (2, std::make_unique<TestChain> (0, 3.0f, &d));   // never run: an audio track
            m.block (512);
            expectEquals (m.out[0][511], 0.5f);
            m.post (Command::Type::Select, 2, 0);
            for (int i = 0; i < 4; ++i)
                m.block (512);
            expectEquals (m.out[0][511], 0.5f);          // MON moved to track 3: the same one chain, once
            expect (m.engine->trackParams (2).monitor.load());
            m.engine->setTrackInput (1, 1, false);       // the input menu: track 2 moves to a free input and monitors it
            m.block (512);
            m.block (512);
            expectEquals (m.out[0][511], 0.75f);         // a track on another input is heard too, dry
            expectEquals (m.callbackAllocations, 0LL);
        }
    }
};

//==============================================================================
class MidiLearnCCTest : public juce::UnitTest
{
public:
    MidiLearnCCTest() : juce::UnitTest ("MidiLearnCC", kCategory) {}

    void runTest() override
    {
        beginTest ("learn a momentary CC (release follows within 400 ms)");
        Rig r;
        r.sizes = { 128 };
        r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
        auto& map = r.engine->mapping();
        const auto e = map.prepareEntry (Target::action (Action::Cycle), BoardSlot::None);
        expect (e >= 0);
        r.engine->beginLearn (e);
        pushCC (*r.engine, 20, 127);
        r.block (128);
        expect (r.engine->isLearning());
        r.run ((int64_t) (0.1 * r.sr));
        pushCC (*r.engine, 20, 0);
        r.block (128);
        expect (! r.engine->isLearning());
        Engine::Learned learned {};
        expect (r.engine->popLearned (learned));
        expectEquals (learned.entry, e);
        auto entry = map.getEntry (e);
        expect (entry.valid);
        expect (entry.binding.type == MidiBinding::Type::CC);
        expectEquals ((int) entry.binding.number, 20);
        expectEquals ((int) entry.binding.channel, 1);
        expect (entry.binding.mode == TriggerMode::Press);
        expect (r.state (0, 0) == ClipState::Empty); // learning never triggers the action

        beginTest ("timestamped CC press starts recording at the exact sample");
        r.post (Command::Type::TransportPlay);
        r.block (128);
        auto mb = ccAt (20, 127, 77);
        const auto p = r.pos();
        r.block (128, &mb);
        expect (r.state (0, 0) == ClipState::Recording);
        expectEquals ((juce::int64) r.anchor (0, 0), (juce::int64) (p + 77));

        auto rel = ccAt (20, 0, 10);
        r.block (128, &rel);
        expect (r.state (0, 0) == ClipState::Recording); // release ignored in press mode

        r.run (10000);
        auto mb2 = ccAt (20, 127, 5);
        const auto p2 = r.pos();
        r.block (128, &mb2);
        expect (r.state (0, 0) == ClipState::Playing);
        expectEquals ((juce::int64) r.length (0, 0), (juce::int64) (p2 + 5 - (p + 77)));
        r.run (1000);
        {
            // the first sample recorded is the one at the press (on the first step of the take's
            // fade-in, with the fold of what was played just past the closing press)
            const auto played = [&] (int64_t i) { return r.rampAt (p + 77 + i); };
            const auto length = r.length (0, 0);
            for (const auto w : { (int64_t) 0, (int64_t) 1, r.declick() - 1 })
                expect (Rig::same (r.sample (0, 0, w), r.takeSample (w, length, played)));
            expectEquals (r.sample (0, 0, r.declick()), r.rampAt (p + 77 + r.declick()));
            expectEquals (r.sample (0, 0, length - 1), r.rampAt (p2 + 5 - 1));
        }

        beginTest ("queued (device) MIDI applies at the start of the next block");
        r.post (Command::Type::Select, 1, 0);
        pushCC (*r.engine, 20, 127);
        const auto p3 = r.pos();
        r.block (128);
        expect (r.state (1, 0) == ClipState::Recording);
        {
            // scene 0 has its loop: the take is phase-locked (anchor = the boundary before the
            // press) and its first recorded sample is the one at the start of the block
            const auto a = r.anchor (1, 0);
            expect (a <= p3 && p3 - a < r.engine->transport().sceneLength[0].load());
            expectEquals (r.sample (1, 0, p3 - a), r.rampAt (p3) * r.fadeIn (0));
            expectEquals (r.sample (1, 0, p3 - a + 100), r.rampAt (p3 + 100) * r.fadeIn (100));
            if (p3 > a)
                expectEquals (r.sample (1, 0, p3 - a - 1), 0.0f);
        }
        pushCC (*r.engine, 20, 0);
        r.block (128);

        beginTest ("wizard learn: other board switches are ignored, a generic mapping is taken over");
        const auto eA = map.bind (Target::action (Action::Undo), { MidiBinding::Type::CC, 1, 24, TriggerMode::Press }, BoardSlot::A);
        expect (eA >= 0);
        { Engine::Learned drop; while (r.engine->popLearned (drop)) {} }
        const auto e2 = map.prepareEntry (Target::action (Action::StopAll), BoardSlot::Stomp);
        r.engine->beginLearn (e2, true);
        pushCC (*r.engine, 24, 127);
        r.block (128);
        pushCC (*r.engine, 24, 0);
        r.block (128);
        expect (r.engine->isLearning());                       // switch A keeps its control
        expect (map.getEntry (eA).valid);
        pushCC (*r.engine, 20, 127);
        r.block (128);
        pushCC (*r.engine, 20, 0);
        r.block (128);
        expect (! r.engine->isLearning());
        expectEquals ((int) map.getEntry (e2).binding.number, 20);
        expect (! map.getEntry (e).valid);                     // the generic Cycle mapping lost CC 20...
        Engine::Learned wizardLearned {};
        expect (r.engine->popLearned (wizardLearned));
        expectEquals (wizardLearned.entry, e2);
        expectEquals (wizardLearned.stolen, e);                      // ...and the panel is told about it

        beginTest ("Note and Program Change learn instantly");
        const auto e3 = map.prepareEntry (Target::action (Action::TapTempo), BoardSlot::None);
        r.engine->beginLearn (e3);
        const uint8_t note[3] = { 0x90, 60, 100 };
        r.engine->pushMidi (note, 3);
        r.block (128);
        expect (map.getEntry (e3).binding.type == MidiBinding::Type::Note);
        const auto e4 = map.prepareEntry (Target::action (Action::NextScene), BoardSlot::None);
        r.engine->beginLearn (e4);
        const uint8_t pc[2] = { 0xc1, 5 };
        r.engine->pushMidi (pc, 2);
        r.block (128);
        expect (map.getEntry (e4).binding.type == MidiBinding::Type::Program);
        expectEquals ((int) map.getEntry (e4).binding.channel, 2);

        beginTest ("mapping persistence round trip");
        MidiMapping copy;
        copy.fromVar (map.toVar());
        for (int i = 0; i < MidiMapping::kMaxEntries; ++i)
            expect (copy.getEntry (i).pack() == map.getEntry (i).pack());
        expectEquals (r.callbackAllocations, 0LL);

        beginTest ("toggle switch (no release): learned as 'any change', one stomp per action");
        {
            Rig t;
            t.sizes = { 128 };
            auto& m = t.engine->mapping();
            const auto te = m.prepareEntry (Target::action (Action::Cycle), BoardSlot::A);
            t.engine->beginLearn (te);
            pushCC (*t.engine, 21, 127);
            t.block (128);
            expect (t.engine->isLearning());
            t.run ((int64_t) (0.45 * t.sr));
            expect (t.engine->isLearning());                   // a slow release is still a momentary switch
            t.run ((int64_t) ((Engine::kToggleDetectSeconds - 0.45 + 0.1) * t.sr));
            expect (! t.engine->isLearning());
            expect (m.getEntry (te).binding.mode == TriggerMode::AnyChange);

            // the toggle now sends 0 on the next stomp: that alone must start recording
            t.run ((int64_t) ((Engine::kHeldReleaseGraceSeconds + 0.1) * t.sr));
            pushCC (*t.engine, 21, 0);
            t.block (128);
            expect (t.state (0, 0) == ClipState::Recording);
            t.run (4800);
            pushCC (*t.engine, 21, 127);
            t.block (128);
            expect (t.state (0, 0) == ClipState::Playing);
            pushCC (*t.engine, 21, 0);
            t.block (128);
            expect (t.state (0, 0) == ClipState::Overdubbing);

            // manual override back to press mode: 0 is then ignored
            m.setTriggerMode (te, TriggerMode::Press);
            pushCC (*t.engine, 21, 0);
            t.block (128);
            expect (t.state (0, 0) == ClipState::Overdubbing);
            expectEquals (t.callbackAllocations, 0LL);
        }

        beginTest ("toggle switch whose first message is 0 is detected immediately");
        {
            Rig t;
            auto& m = t.engine->mapping();
            const auto te = m.prepareEntry (Target::action (Action::StopAll), BoardSlot::None);
            t.engine->beginLearn (te);
            pushCC (*t.engine, 22, 0);
            t.block (64);
            expect (! t.engine->isLearning());
            expect (m.getEntry (te).binding.mode == TriggerMode::AnyChange);
        }

        beginTest ("direct track cycle acts on its own track and selects it");
        {
            Rig t;
            auto& m = t.engine->mapping();
            m.bind (Target::action (Action::CycleTrack3), { MidiBinding::Type::CC, 1, 30, TriggerMode::Press });
            pushCC (*t.engine, 30, 127);
            t.block (64);
            expect (t.state (2, 0) == ClipState::Recording);
            expectEquals (t.engine->transport().selectedTrack.load(), 2);
        }

        beginTest ("expression pedal: continuous, smoothed, switchable by the toe switch");
        {
            Rig t;
            t.sizes = { 64 };
            // track volume shapes the loops (live monitoring has its own level): play a 0.5 clip
            for (int k = 0; k < kMaxTracks; ++k)
                t.engine->trackParams (k).monitor.store (false);
            t.source = [] (int64_t, int) { return 0.0f; };
            std::vector<float> half (4800, 0.5f);
            const float* ph[1] = { half.data() };
            expect (t.engine->installClip (0, 0, ph, 1, 4800));
            t.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            t.post (Command::Type::LaunchScene, 0, 0);
            t.block (64);
            expect (t.state (0, 0) == ClipState::Playing);
            auto& m = t.engine->mapping();
            const auto pe = m.prepareEntry (Target::continuous (Continuous::Expression), BoardSlot::ExpressionPedal);
            t.engine->beginLearn (pe, true);
            const uint8_t noteOn[3] = { 0x90, 64, 100 };
            t.engine->pushMidi (noteOn, 3); // notes can't drive a continuous target
            t.block (64);
            expect (t.engine->isLearning());
            pushCC (*t.engine, 7, 90);
            t.block (64);
            expect (! t.engine->isLearning());
            expect (m.getEntry (pe).target.isContinuous());

            pushCC (*t.engine, 7, 127);
            t.run (20000);
            expectWithinAbsoluteError (t.engine->trackParams (0).volume.load(), 1.0f, 1.0e-6f);
            expectWithinAbsoluteError (t.out[0][(size_t) t.lastBlock - 1], 0.5f, 1.0e-4f);

            float maxStep = 0.0f, prev = t.out[0][(size_t) t.lastBlock - 1];
            t.onBlock = [&] (int n)
            {
                for (int i = 0; i < n; ++i)
                {
                    maxStep = std::max (maxStep, std::abs (t.out[0][(size_t) i] - prev));
                    prev = t.out[0][(size_t) i];
                }
            };
            pushCC (*t.engine, 7, 0);
            t.run (20000);
            t.onBlock = nullptr;
            expectWithinAbsoluteError (t.engine->trackParams (0).volume.load(), 0.0f, 1.0e-6f);
            expectWithinAbsoluteError (prev, 0.0f, 1.0e-4f);
            expect (maxStep < 0.01f, "zipper step " + juce::String (maxStep));

            const auto toe = m.prepareEntry (Target::action (Action::ToggleExpressionTarget), BoardSlot::ToeSwitch);
            auto toeEntry = m.getEntry (toe);
            toeEntry.valid = true;
            toeEntry.binding = { MidiBinding::Type::CC, 1, 8, TriggerMode::AnyChange };
            m.setEntry (toe, toeEntry);
            pushCC (*t.engine, 8, 127);
            t.block (64);
            expectEquals (t.engine->transport().expressionTarget.load(), (int) ExpressionTarget::Feedback);
            pushCC (*t.engine, 7, 127);
            t.block (64);
            expectWithinAbsoluteError (t.engine->transport().feedback.load(), 1.0f, 1.0e-6f);
            pushCC (*t.engine, 7, 0);
            t.block (64);
            expectWithinAbsoluteError (t.engine->transport().feedback.load(), 0.0f, 1.0e-6f);
            expectWithinAbsoluteError (t.engine->trackParams (0).volume.load(), 0.0f, 1.0e-6f);
            pushCC (*t.engine, 8, 0); // toggle switch: next message flips back
            t.block (64);
            expectEquals (t.engine->transport().expressionTarget.load(), (int) ExpressionTarget::TrackVolume);
            expectEquals (t.callbackAllocations, 0LL);
        }

        beginTest ("FBV Shortboard default layout only fills captured slots");
        {
            MidiMapping m;
            m.bind (Target::action (Action::Cycle), { MidiBinding::Type::CC, 1, 40, TriggerMode::Press }, BoardSlot::A);
            m.bind (Target::action (Action::Cycle), { MidiBinding::Type::CC, 1, 41, TriggerMode::Press }, BoardSlot::BankUp);
            m.applyShortboardDefaults();
            expect (m.getEntry (m.findBoardEntry (BoardSlot::A)).target == Target::action (Action::CycleTrack1));
            expect (m.getEntry (m.findBoardEntry (BoardSlot::BankUp)).target == Target::action (Action::PageSwitchesUp));
            expectEquals (m.findBoardEntry (BoardSlot::B), -1);
        }
    }
};

//==============================================================================
class MetronomeTest : public juce::UnitTest
{
public:
    MetronomeTest() : juce::UnitTest ("Metronome", kCategory) {}

    void runTest() override
    {
        beginTest ("clicks on every beat, accented downbeat");
        Rig r;
        r.sizes = { 100, 333 };
        for (int t = 0; t < kMaxTracks; ++t)
            r.engine->trackParams (t).monitor.store (false);
        r.source = [] (int64_t, int) { return 0.0f; };   // silence (monitoring fades out over 8 ms)
        r.post (Command::Type::SetTempo, 0, 0, 0, 120.0);
        r.post (Command::Type::SetMetronome, 0, 0, 1);
        r.post (Command::Type::TransportPlay);

        std::vector<float> rec;
        r.onBlock = [&] (int n) { rec.insert (rec.end(), r.out[0].begin(), r.out[0].begin() + n); };
        r.run (48000 * 2 + 10);
        r.onBlock = nullptr;

        for (int k = 0; k < 4; ++k)
        {
            const auto b = (size_t) (k * 24000);
            expectEquals (rec[b], 0.0f);   // sine starts at zero
            expect (rec[b + 1] != 0.0f);
            if (k > 0)
                expectEquals (rec[b - 1], 0.0f);
        }

        auto peak = [&] (size_t from)
        {
            float m = 0;
            for (size_t i = from; i < from + 1000; ++i)
                m = std::max (m, std::abs (rec[i]));
            return m;
        };
        expect (peak (0) > peak (24000) * 1.2f);
        expect (peak (96000) > peak (72000) * 1.2f);
        expectEquals (r.callbackAllocations, 0LL);

        beginTest ("7/8 triplets and 5/4 eighths keep their exact sample positions across callbacks");
        struct ClickGrid { int beats, unit; double bpm; MetronomeSubdivision subdivision; int divisions; };
        for (const auto spec : { ClickGrid { 7, 8, 119.7, MetronomeSubdivision::Triplets, 3 },
                                 ClickGrid { 5, 4, 137.5, MetronomeSubdivision::Eighths, 2 } })
        {
            Rig clicks (48000, 0.1);
            clicks.sizes = { 113, 64, 329 };
            clicks.source = [] (int64_t, int) { return 0.0f; };
            clicks.post (Command::Type::SetTimeSignature, 0, 0, spec.beats, 0.0, spec.unit);
            clicks.post (Command::Type::SetTempo, 0, 0, 0, spec.bpm);
            clicks.post (Command::Type::SetMetronome, 0, 0, 1);
            clicks.post (Command::Type::SetMetronomeSubdivision, 0, 0, (int) spec.subdivision);
            clicks.post (Command::Type::SetMetronomeBeat, 2, 0, (int) MetronomeBeat::Silent);
            clicks.post (Command::Type::TransportPlay);
            const TempoGrid grid { clicks.sr, spec.bpm, spec.beats, spec.unit };
            for (int tick = 0; tick <= spec.beats * spec.divisions; ++tick)
            {
                const auto sample = (int64_t) std::llround (grid.beatLength() * (double) tick / spec.divisions);
                if (sample > 0)
                {
                    clicks.runTo (sample);
                    expectEquals (clicks.out[0][(size_t) clicks.lastBlock - 1], 0.0f);
                }
                clicks.block (2);
                expectEquals (clicks.out[0][0], 0.0f);
                const bool silentBeat = (tick / spec.divisions) % spec.beats == 2;
                expect ((clicks.out[0][1] == 0.0f) == silentBeat,
                        juce::String (spec.beats) + "/" + juce::String (spec.unit) + ", subdivision " + juce::String (tick));
            }
            expectEquals (clicks.callbackAllocations, 0LL);
        }

        beginTest ("two independently leveled destinations use sparse device channels");
        {
            Rig routed (48000, 0.1);
            routed.source = [] (int64_t, int) { return 0.0f; };
            routed.engine->audioStopped();
            routed.numOut = 6;
            routed.out.resize (6, std::vector<float> (8192, 0.0f));
            routed.engine->setChannelMaps ({ 0, 1 }, { 0, 1, 2, 3, 6, 7 });
            expect (routed.engine->postMetronomeRoute (0, { 2, 2, -6.0f, true }));
            expect (routed.engine->postMetronomeRoute (1, { 7, 1, -12.0f, true }));
            expect (routed.engine->postMetronomeRoute (2, { 6, 1, 0.0f, false }));
            routed.run (16000);
            routed.post (Command::Type::SetMetronome, 0, 0, 1);
            routed.post (Command::Type::TransportPlay);
            routed.block (240);
            const auto ratio = metronomeGainFromDb (-6.0f);
            for (size_t i = 1; i < 240; ++i)
            {
                expectEquals (routed.out[0][i], 0.0f);
                expectEquals (routed.out[1][i], 0.0f);
                expectEquals (routed.out[4][i], 0.0f);
                expectEquals (routed.out[2][i], routed.out[3][i]);
                expectWithinAbsoluteError (routed.out[5][i], routed.out[2][i] * ratio, 2.0e-6f);
            }
            expect (routed.out[2][1] != 0.0f);
            expectEquals (routed.callbackAllocations, 0LL);
        }

        beginTest ("master and accent level changes are smoothed during a click");
        {
            Rig steady (48000, 0.1), changed (48000, 0.1);
            for (auto* rig : { &steady, &changed })
            {
                rig->source = [] (int64_t, int) { return 0.0f; };
                rig->post (Command::Type::SetMetronome, 0, 0, 1);
                rig->post (Command::Type::TransportPlay);
                rig->block (128);
            }
            constexpr auto accentDb = -12.0f;
            changed.post (Command::Type::SetMetronomeLevel, 0, 0, 0, 0.05);
            changed.post (Command::Type::SetMetronomeAccentLevel, 0, 0, 0, accentDb);
            steady.block (384);
            changed.block (384);
            const auto accent = metronomeGainFromDb (accentDb);
            for (const auto i : { 0, 10, 111, 312 })
            {
                const auto decay = (float) std::exp (-(double) (i + 1) / (0.015 * changed.sr));
                const auto masterRatio = 0.1f + 0.9f * decay;
                const auto accentRatio = accent + (1.0f - accent) * decay;
                expectWithinAbsoluteError (changed.out[0][(size_t) i],
                                           steady.out[0][(size_t) i] * masterRatio * accentRatio, 2.0e-6f);
            }
            expectEquals (changed.callbackAllocations, 0LL);
        }

        beginTest ("count-in clicks while click is disabled and stops at record start");
        {
            Rig countIn (48000, 2.5);
            countIn.source = [] (int64_t, int) { return 0.0f; };
            countIn.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
            countIn.post (Command::Type::SetCountIn, 0, 0, 1);
            countIn.cycle (0, 0);
            countIn.block (2);
            expect (countIn.out[0][1] != 0.0f);
            countIn.runTo (96000);
            countIn.block (2);
            expect (countIn.state (0, 0) == ClipState::Recording);
            expectEquals (countIn.out[0][0], 0.0f);
            expectEquals (countIn.out[0][1], 0.0f);
            expectEquals (countIn.callbackAllocations, 0LL);
        }
    }
};

//==============================================================================
class NoAllocationInCallbackTest : public juce::UnitTest
{
public:
    NoAllocationInCallbackTest() : juce::UnitTest ("NoAllocationInCallback", kCategory) {}

    void runTest() override
    {
        beginTest ("guard detects allocations");
        {
            const auto before = allocguard::count();
            {
                allocguard::Scope guard;
                // Direct calls keep the optimizer from eliding the replaceable allocation.
                void* volatile memory = ::operator new (sizeof (int));
                ::operator delete (memory);
            }
            expectEquals (allocguard::count() - before, 2LL);
        }

        for (const auto pressMode : { PressMode::Overdub, PressMode::Mute })
        {
            beginTest (juce::String ("randomised session never allocates in process(), press mode ")
                       + (pressMode == PressMode::Mute ? "MUTE" : "OVERDUB"));
            bool destroyed = false;
            Rig r;
            r.engine->setPressMode (pressMode);
            r.sizes = { 1, 17, 64, 128, 333, 512, 1024, 4096 };
            auto& map = r.engine->mapping();
            map.bind (Target::action (Action::Cycle), { MidiBinding::Type::CC, 1, 20, TriggerMode::Press });
            map.bind (Target::action (Action::Undo), { MidiBinding::Type::CC, 1, 21, TriggerMode::AnyChange });
            map.bind (Target::continuous (Continuous::Expression), { MidiBinding::Type::CC, 1, 7, TriggerMode::Press });

            juce::Random rng (1234);
            juce::MidiBuffer timed;

            for (int step = 0; step < 600; ++step)
            {
                const auto t = rng.nextInt (4);
                const auto s = rng.nextInt (4);
                switch (rng.nextInt (22))
                {
                    case 0: case 1: case 2: r.cycle (t, s); break;
                    case 3: r.post (Command::Type::LaunchScene, 0, s); break;
                    case 4: r.post (Command::Type::StopTrack, t, s); break;
                    case 5: r.post (Command::Type::Undo, t, s); break;
                    case 6: r.post (Command::Type::Redo, t, s); break;
                    case 7: r.post (Command::Type::Select, t, s); break;
                    case 8: r.engine->postAction ((Action) rng.nextInt (kNumActions)); break;
                    case 9: if (rng.nextInt (4) == 0) r.post (Command::Type::Clear, t, s); break;
                    case 10: r.post (Command::Type::Halve, t, s); break;
                    case 11: pushCC (*r.engine, 20, 127); pushCC (*r.engine, 20, 0); break;
                    case 12: pushCC (*r.engine, 7, rng.nextInt (128)); break;
                    case 13: r.post (Command::Type::SetQuantize, 0, 0, rng.nextInt (4)); break;
                    case 14: r.engine->doubleClipLength (t, s); break;
                    case 15: r.engine->copyClip (t, s, t, (s + 1) % 4); break;
                    case 16: r.engine->moveClip (t, s, rng.nextInt (4), rng.nextInt (4)); break;
                    case 17:
                    {
                        // the looper's input chain (a latency of its own, sometimes none) or a track's chain
                        auto chain = rng.nextBool() ? std::make_unique<TestChain> (rng.nextInt (64), 1.0f, &destroyed) : nullptr;
                        if (rng.nextBool())
                            r.engine->setInputChain (std::move (chain));
                        else
                            r.engine->setTrackChain (t, std::move (chain));
                        break;
                    }
                    case 18: r.post (Command::Type::SetDeviceLatency, 0, 0, rng.nextInt (200), 0.0, rng.nextInt (200)); break;
                    case 19: r.post (Command::Type::SetMode, 0, 0, rng.nextInt (2)); break;
                    case 20: if (rng.nextInt (10) == 0) r.post (Command::Type::StopAll); break;
                    case 21: r.engine->beginLearn (map.prepareEntry (Target::action (Action::TapTempo), BoardSlot::None)); pushCC (*r.engine, 50 + rng.nextInt (5), 127); break;
                    default: break;
                }
                if (pressMode == PressMode::Mute && rng.nextInt (8) == 0)
                {
                    // press to mute: the menu's overdub, the timing setting, the mixer's M
                    r.post (Command::Type::Overdub, t, s);
                    r.engine->setMuteTiming ((MuteTiming) rng.nextInt (3));
                    r.engine->trackParams (t).mute.store (rng.nextBool());
                }

                if (rng.nextInt (5) == 0)
                {
                    timed.clear();
                    timed.addEvent (juce::MidiMessage::controllerEvent (1, 20, 127), rng.nextInt (64));
                    timed.addEvent (juce::MidiMessage::controllerEvent (1, 7, rng.nextInt (128)), rng.nextInt (64));
                    r.block (64, &timed);
                }
                r.run (1 + rng.nextInt (6000));
            }

            expectEquals (r.callbackAllocations, 0LL);
        }
    }
};

//==============================================================================
/** Press to mute (the default press mode): a press on a playing loop mutes its track with a
    10 ms fade while the loop runs on in phase; the next press brings it back where it would be. */
class PressToMuteTest : public juce::UnitTest
{
public:
    PressToMuteTest() : juce::UnitTest ("PressToMute", kCategory) {}

    /** One output sample and the transport position it played at. */
    struct Heard { int64_t pos; float value; };

    static std::vector<Heard> listen (Rig& r, int64_t samples)
    {
        std::vector<Heard> heard;
        while (samples > 0)
        {
            const auto n = (int) std::min<int64_t> (samples, r.nextSize());
            const auto start = r.pos();
            r.block (n);
            for (int i = 0; i < n; ++i)
                heard.push_back ({ start + i, r.out[0][(size_t) i] });
            samples -= n;
        }
        return heard;
    }

    static void quiet (Rig& r)
    {
        for (int t = 0; t < kMaxTracks; ++t)
            r.engine->trackParams (t).monitor.store (false);   // only loops reach the output
    }

    /** A clip of `len` samples (value = base + index % 97) on (t, s), launched now in Tempo mode at 120 BPM. */
    static std::vector<float> launchClip (Rig& r, int t, int s, int64_t len, float base)
    {
        std::vector<float> clip ((size_t) len);
        for (int64_t i = 0; i < len; ++i)
            clip[(size_t) i] = base + (float) (i % 97);
        const float* data[1] = { clip.data() };
        r.engine->installClip (t, s, data, 1, len);
        r.run (64);
        r.post (Command::Type::Launch, t, s);
        r.run (64);
        return clip;
    }

    void runTest() override
    {
        constexpr double sr = 48000.0;
        const auto fade = (int64_t) std::llround (Engine::kMuteFadeSeconds * sr);   // 480 samples

        beginTest ("the engine and a fresh settings file start in MUTE, Instant");
        {
            Engine engine;
            expect (engine.pressMode() == PressMode::Mute);
            expect (engine.muteTiming() == MuteTiming::Instant);
        }

        beginTest ("record, play, then a press mutes: silent within 10 ms while the playhead runs on");
        Rig r;
        r.engine->setPressMode (PressMode::Mute);
        quiet (r);
        r.sizes = { 64, 37, 128 };
        const int64_t n = 4800;
        recordMaster (r, n);
        expect (r.state (0, 0) == ClipState::Playing);
        const auto clip = r.copyClip (0, 0);
        const auto anchor = r.anchor (0, 0);
        const auto loopValue = [&] (int64_t p) { auto w = (p - anchor) % n; if (w < 0) w += n; return clip[(size_t) w]; };
        {
            const auto heard = listen (r, 300);
            int wrong = 0;
            for (const auto& h : heard)
                wrong += h.value != loopValue (h.pos);
            expectEquals (wrong, 0);   // the loop plays sample-exactly before the press
        }

        r.cycle (0, 0);
        const auto pressedAt = r.pos();
        auto heard = listen (r, 3 * n);
        expect (r.engine->trackParams (0).mute.load());
        expect (r.state (0, 0) == ClipState::Playing);         // still playing: only silent
        expectEquals ((juce::int64) r.anchor (0, 0), (juce::int64) anchor);
        expectEquals ((juce::int64) r.pos(), (juce::int64) (pressedAt + 3 * n));   // the playhead keeps advancing
        {
            int loud = 0, louderThanLoop = 0;
            for (const auto& h : heard)
            {
                const auto since = h.pos - pressedAt;
                if (since >= fade && h.value != 0.0f) ++loud;
                if (std::abs (h.value) > std::abs (loopValue (h.pos)) + 1.0e-3f) ++louderThanLoop;
            }
            expectEquals (loud, 0);
            expectEquals (louderThanLoop, 0);
            expect (std::abs (heard[(size_t) (fade / 2)].value) < 0.6f * std::abs (loopValue (heard[(size_t) (fade / 2)].pos)));
        }

        beginTest ("the next press unmutes in phase: after the fade every sample is the unmuted loop at that position");
        r.cycle (0, 0);
        const auto unmutedAt = r.pos();
        heard = listen (r, 2 * n);
        expect (! r.engine->trackParams (0).mute.load());
        {
            int wrong = 0, louderThanLoop = 0;
            for (const auto& h : heard)
            {
                if (h.pos - unmutedAt >= fade && h.value != loopValue (h.pos)) ++wrong;
                if (std::abs (h.value) > std::abs (loopValue (h.pos)) + 1.0e-3f) ++louderThanLoop;
            }
            expectEquals (wrong, 0);
            expectEquals (louderThanLoop, 0);
            expect (heard.front().value != loopValue (heard.front().pos));   // it faded in, no step
        }

        beginTest ("the mixer's M and the press share one mute");
        r.engine->trackParams (0).mute.store (true);    // M in the mixer / track header
        r.run (fade + 64);
        expect (listen (r, 64).back().value == 0.0f);
        r.cycle (0, 0);                                  // the press sees M: it unmutes
        r.run (fade + 64);
        expect (! r.engine->trackParams (0).mute.load());
        {
            const auto h = listen (r, 64).back();
            expectEquals (h.value, loopValue (h.pos));
        }
        r.cycle (0, 0);                                  // the press mutes: M shows it
        r.run (8);
        expect (r.engine->trackParams (0).mute.load());
        r.engine->trackParams (0).mute.store (false);   // M off brings it back
        r.run (fade + 64);
        {
            const auto h = listen (r, 64).back();
            expectEquals (h.value, loopValue (h.pos));
        }

        beginTest ("a press never starts an overdub; the clip menu's Overdub does, and a press finishes it");
        for (int i = 0; i < 6; ++i)
        {
            r.cycle (0, 0);
            r.run (500);
            expect (r.state (0, 0) == ClipState::Playing);
        }
        expectEquals (r.slot (0, 0).layerCount.load(), 1);
        expect (! r.engine->trackParams (0).mute.load());   // six presses: unmuted again
        r.post (Command::Type::Overdub, 0, 0);
        r.run (64);
        expect (r.state (0, 0) == ClipState::Overdubbing);
        r.run (1000);
        r.cycle (0, 0);
        r.run (64);
        expect (r.state (0, 0) == ClipState::Playing);
        expectEquals (r.slot (0, 0).layerCount.load(), 2);
        expect (! r.engine->trackParams (0).mute.load());   // finishing the overdub mutes nothing
        r.run (r.declick());   // that layer has faded out: the next overdub is a layer of its own
        r.post (Command::Type::Overdub, 0, 0);
        r.run (64);
        r.post (Command::Type::Overdub, 0, 0);   // the menu's "Finish overdub"
        r.run (64);
        expect (r.state (0, 0) == ClipState::Playing);
        expectEquals (r.slot (0, 0).layerCount.load(), 3);
        expectEquals (r.callbackAllocations, 0LL);

        beginTest ("Next beat / Next bar: the change lands on the grid; a second press before it calls it off");
        {
            Rig g;
            g.engine->setPressMode (PressMode::Mute);
            quiet (g);
            g.sizes = { 100, 64, 333 };
            g.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
            g.post (Command::Type::SetTempo, 0, 0, 0, 120.0);
            g.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            const int64_t len = 96000;   // one bar at 120 BPM
            const auto loop = launchClip (g, 0, 0, len, 1.0f);
            const auto a = g.anchor (0, 0);
            const auto value = [&] (int64_t p) { auto w = (p - a) % len; if (w < 0) w += len; return loop[(size_t) w]; };
            const auto& ts = g.engine->transport();
            const TempoGrid grid { sr, ts.bpm.load(), ts.numerator.load(), ts.denominator.load(), ts.origin.load() };
            expectWithinAbsoluteError (grid.beatLength(), 24000.0, 1.0e-6);

            g.runTo (a + 10000);
            g.engine->setMuteTiming (MuteTiming::NextBar);
            g.cycle (0, 0);
            g.run (64);
            const auto bar = grid.ceilToGrid (a + 10000, grid.barLength());
            expectEquals ((int) ts.mutePending[0].load(), 1);
            expect (! g.engine->trackParams (0).mute.load());
            auto h = listen (g, bar - g.pos() + 2 * fade);
            int early = 0, late = 0;
            for (const auto& x : h)
            {
                if (x.pos < bar && x.value != value (x.pos)) ++early;     // full level up to the bar
                if (x.pos >= bar + fade && x.value != 0.0f) ++late;       // silent 10 ms after it
            }
            expectEquals (early, 0);
            expectEquals (late, 0);
            expect (g.engine->trackParams (0).mute.load());
            expectEquals ((int) ts.mutePending[0].load(), 0);

            g.engine->setMuteTiming (MuteTiming::NextBeat);
            g.runTo (bar + 30000);
            g.cycle (0, 0);
            g.run (64);
            const auto beat = grid.ceilToGrid (bar + 30000, grid.beatLength());
            expectEquals ((juce::int64) beat, (juce::int64) (bar + 48000));
            expectEquals ((int) ts.mutePending[0].load(), 2);
            h = listen (g, beat - g.pos() + 2 * fade);
            early = late = 0;
            for (const auto& x : h)
            {
                if (x.pos < beat && x.value != 0.0f) ++early;               // silent up to the beat
                if (x.pos >= beat + fade && x.value != value (x.pos)) ++late; // in phase after it
            }
            expectEquals (early, 0);
            expectEquals (late, 0);
            expect (! g.engine->trackParams (0).mute.load());

            g.runTo (beat + 1000);
            g.cycle (0, 0);   // mute at the next beat...
            g.run (64);
            g.cycle (0, 0);   // ...called off before it
            g.run (64);
            expectEquals ((int) ts.mutePending[0].load(), 0);
            g.runTo (beat + 2 * 24000 + 1000);
            expect (! g.engine->trackParams (0).mute.load());
            expectEquals (g.callbackAllocations, 0LL);
        }

        beginTest ("solo still works, and mute wins over solo");
        {
            Rig m;
            m.engine->setPressMode (PressMode::Mute);
            quiet (m);
            m.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
            m.post (Command::Type::SetTempo, 0, 0, 0, 120.0);
            m.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            std::vector<float> ones (4800, 1.0f), tens (4800, 10.0f);
            const float* p1[1] = { ones.data() };
            const float* p10[1] = { tens.data() };
            m.engine->installClip (0, 0, p1, 1, 4800);
            m.engine->installClip (1, 0, p10, 1, 4800);
            m.run (64);
            m.post (Command::Type::LaunchScene, 0, 0);
            const auto settle = [&m] { m.run (48000); return listen (m, 1).front().value; };
            expectEquals (settle(), 11.0f);
            m.cycle (0, 0);                                   // press: track 1 muted
            expectEquals (settle(), 10.0f);
            m.engine->trackParams (1).solo.store (true);
            expectEquals (settle(), 10.0f);
            m.cycle (0, 0);                                   // unmuted, but track 2 is soloed
            expectEquals (settle(), 10.0f);
            m.engine->trackParams (1).solo.store (false);
            expectEquals (settle(), 11.0f);
            m.engine->trackParams (1).solo.store (true);
            m.cycle (1, 0);                                   // the soloed track muted by a press
            expectEquals (settle(), 0.0f);
            expectEquals (m.callbackAllocations, 0LL);
        }

        beginTest ("a stopped clip: a press launches it in sync on the launch quantisation (and unmutes its track)");
        {
            Rig q;
            q.engine->setPressMode (PressMode::Mute);
            quiet (q);
            q.sizes = { 128, 50 };
            q.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
            q.post (Command::Type::SetTempo, 0, 0, 0, 120.0);
            q.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            const int64_t len = 96000;   // one bar
            q.engine->trackParams (1).outputChannel.store (2);   // track 2 only keeps time
            std::vector<float> loop ((size_t) len), other ((size_t) len, 5.0f);
            for (int64_t i = 0; i < len; ++i)
                loop[(size_t) i] = 1.0f + (float) (i % 97);
            const float* p0[1] = { loop.data() };
            const float* p1[1] = { other.data() };
            q.engine->installClip (0, 0, p0, 1, len);
            q.engine->installClip (1, 0, p1, 1, len);
            q.run (64);
            q.post (Command::Type::LaunchScene, 0, 0);
            q.run (64);
            expectEquals ((juce::int64) q.anchor (0, 0), (juce::int64) q.anchor (1, 0));
            q.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Bar);
            q.cycle (0, 0);                                     // muted...
            q.run (64);
            q.post (Command::Type::StopTrack, 0, 0);            // ...then stopped at the bar
            q.runTo (q.anchor (1, 0) + len + 1000);
            expect (q.state (0, 0) == ClipState::Stopped);
            expect (q.state (1, 0) == ClipState::Playing);

            const auto& ts = q.engine->transport();
            const TempoGrid grid { sr, ts.bpm.load(), ts.numerator.load(), ts.denominator.load(), ts.origin.load() };
            const auto pressAt = q.pos();
            q.cycle (0, 0);                                     // press: queued for the next bar
            q.run (64);
            expect (q.slot (0, 0).getPending() == Pending::Play);
            expect (q.engine->trackParams (0).mute.load());      // still muted until it starts
            const auto next = grid.ceilToGrid (pressAt, grid.barLength());
            expectEquals ((juce::int64) next, (juce::int64) (q.anchor (1, 0) + 2 * len));   // track 2's loop start
            q.runTo (next + 10);
            expect (q.state (0, 0) == ClipState::Playing);
            expectEquals ((juce::int64) q.anchor (0, 0), (juce::int64) next);
            expect (! q.engine->trackParams (0).mute.load());
            q.run (fade);
            const auto h = listen (q, 512);
            int wrong = 0;
            for (const auto& x : h)
                wrong += x.value != loop[(size_t) ((x.pos - q.anchor (1, 0)) % len)];   // in phase with track 2
            expectEquals (wrong, 0);
            expectEquals (q.callbackAllocations, 0LL);
        }
    }
};

static PressToMuteTest pressToMuteTest;
static RecordLengthFreeModeTest recordLengthFreeModeTest;
static RecordLengthTempoModeTest recordLengthTempoModeTest;
static QuantizedStartAcrossBlocksTest quantizedStartAcrossBlocksTest;
static OverdubSumWraparoundTest overdubSumWraparoundTest;
static UndoRedoLayerTest undoRedoLayerTest;
static SceneLaunchTest sceneLaunchTest;
static LatencyCompensationTest latencyCompensationTest;
static InputFxHookTest inputFxHookTest;
static MidiLearnCCTest midiLearnCCTest;
static MetronomeTest metronomeTest;
static NoAllocationInCallbackTest noAllocationInCallbackTest;
