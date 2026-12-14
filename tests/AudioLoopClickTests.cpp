// Looping an audio input: a loop of a sustained sound never jumps (a click or pop) at its seam,
// when it starts, stops, changes scene, takes an overdub or loses one. The input is a steady
// sine whose period does not divide the loop, so every hard edge shows as a step far above the
// sine's own slope.

#include "TestRig.h"

#include <juce_core/juce_core.h>
#include <algorithm>
#include <cmath>

namespace
{
using namespace lmtest;

constexpr float kAmplitude = 0.15f;
constexpr double kHz = 110.0;
/** The sine steps by at most amplitude * 2 pi f / rate = 0.0022 a sample; two of them (the live
    input and a loop, or a loop and its overdub) by twice that. A cut is up to 0.15 or 0.3. */
constexpr float kPop = 0.02f;

struct AudioRig
{
    explicit AudioRig (bool monitor, double rate = 48000.0, double maxClip = 20.0) : r (rate, maxClip, 0, 4, false, true, 0.0f, 0.0f, false)
    {
        r.source = [] (int64_t clock, int)
        {
            return kAmplitude * (float) std::sin (juce::MathConstants<double>::twoPi * kHz * (double) clock / 48000.0);
        };
        r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
        r.post (Command::Type::SetCountIn, 0, 0, 0);
        r.post (Command::Type::SetMetronome, 0, 0, 0);
        r.post (Command::Type::Select, 0, 0);
        for (int t = 0; t < kMaxTracks; ++t)
            r.engine->trackParams (t).monitor.store (monitor);
        r.block (64);
        run (4800);   // the monitor has settled
    }

    void run (int64_t samples)
    {
        for (int64_t done = 0; done < samples;)
        {
            const auto n = (int) std::min<int64_t> (64, samples - done);
            r.block (n);
            out.insert (out.end(), r.out[0].begin(), r.out[0].begin() + n);
            done += n;
        }
    }
    void step (int n = 1) { run (n); }
    size_t mark() const { return out.size(); }

    float maxStep (size_t from, size_t to) const
    {
        float step = 0.0f;
        for (size_t i = std::max<size_t> (from, 1); i < std::min (to, out.size()); ++i)
            step = std::max (step, std::abs (out[i] - out[i - 1]));
        return step;
    }

    Rig r;
    std::vector<float> out;
};

float clipMaxStep (const std::vector<float>& clip)
{
    float step = clip.empty() ? 0.0f : std::abs (clip.front() - clip.back());   // the loop seam
    for (size_t i = 1; i < clip.size(); ++i)
        step = std::max (step, std::abs (clip[i] - clip[i - 1]));
    return step;
}
} // namespace

//==============================================================================
class AudioLoopClicksTest : public juce::UnitTest
{
public:
    AudioLoopClicksTest() : juce::UnitTest ("AudioLoopClicks", "Engine") {}

    void runTest() override
    {
        constexpr int64_t kSecond = 48000;
        constexpr int64_t kTake = 35111;   // 0.73 s: the sine is mid-cycle at both ends

        for (const bool monitor : { false, true })
        {
            const juce::String with = monitor ? " (monitor on)" : " (monitor off)";
            const auto check = [this] (AudioRig& a, size_t from, const juce::String& what)
            {
                expectLessThan (a.maxStep (from, a.mark()), kPop, what);
            };

            beginTest ("a take of a sustained sound: its start, its end and every wrap" + with);
            {
                AudioRig a (monitor);
                const auto at = a.mark();
                a.r.cycle (0, 0);
                a.step();
                a.run (kTake);
                a.r.cycle (0, 0);
                a.step();
                a.run (kTake * 3 + 1234);
                expect (a.r.state (0, 0) == ClipState::Playing);
                check (a, at, "no jump when the take starts, closes or wraps");
                expectLessThan (clipMaxStep (a.r.copyClip (0, 0)), kPop, "the clip runs from its end into its start without a jump");
                expectEquals (a.r.callbackAllocations, 0LL);
            }

            beginTest ("stop, play, scene switches and clear on a playing audio loop" + with);
            {
                AudioRig a (monitor);
                a.r.engine->setSceneSwitch (SceneSwitch::Immediate);
                a.r.cycle (0, 0);
                a.step();
                a.run (kTake);
                a.r.cycle (0, 0);
                a.step();
                a.run (kTake + 4321);

                auto at = a.mark();
                a.r.post (Command::Type::StopAll);
                a.step();
                a.run (kSecond / 4);
                check (a, at, "stop all, mid-loop");

                at = a.mark();
                a.r.post (Command::Type::LaunchScene, 0, 0);
                a.step();
                a.run (kTake / 2 + 77);
                check (a, at, "the loop starts again");

                at = a.mark();
                a.r.cycle (0, 1);                 // a take in scene 2 stops scene 1 mid-loop
                a.step();
                a.run (kTake);
                a.r.cycle (0, 1);
                a.step();
                a.run (kTake + 999);
                check (a, at, "a scene switch by a new take");

                at = a.mark();
                a.r.post (Command::Type::LaunchScene, 0, 0);   // immediate: scene 2 stops mid-loop
                a.step();
                a.run (kTake + 555);
                check (a, at, "an immediate scene switch");

                at = a.mark();
                a.r.post (Command::Type::Clear, 0, 0);
                a.step();
                a.run (kSecond / 4);
                check (a, at, "a cleared loop, mid-loop");
                expectEquals (a.r.callbackAllocations, 0LL);
            }

            beginTest ("an overdub of a sustained sound: punch-in, punch-out and undo" + with);
            {
                AudioRig a (monitor);
                a.r.cycle (0, 0);
                a.step();
                a.run (kTake);
                a.r.cycle (0, 0);
                a.step();
                a.run (kTake + 3000);

                auto at = a.mark();
                a.r.post (Command::Type::Overdub, 0, 0);
                a.step();
                a.run (kTake / 3);
                a.r.post (Command::Type::Overdub, 0, 0);
                a.step();
                a.run (kTake * 2 + 100);
                check (a, at, "the overdub's two ends, heard on the passes after it");
                expectLessThan (clipMaxStep (a.r.copyClip (0, 0)), kPop, "the layer starts and ends in the clip without a jump");

                at = a.mark();
                a.r.post (Command::Type::Undo, 0, 0);          // the layer leaves under the playhead
                a.step();
                a.run (kTake + 100);
                check (a, at, "undo");
                expectEquals (a.r.callbackAllocations, 0LL);
            }
            beginTest ("a take closed late beside a playing loop: the overshoot wrapped into its start leaves no jump" + with);
            {
                AudioRig a (monitor);
                a.r.cycle (0, 0);
                a.step();
                a.run (kTake);
                a.r.cycle (0, 0);                 // track 1: the scene's loop
                a.step();
                a.run (kTake * 2 + kTake * 3 / 10);
                a.r.post (Command::Type::Select, 1, 0);
                const auto at = a.mark();
                a.r.cycle (1, 0);                 // track 2 starts 0.3 loops in ...
                a.step();
                a.run (kTake * 9 / 10);
                a.r.cycle (1, 0);                 // ... and is closed 0.2 loops past the loop end
                a.step();
                a.run (kTake * 3 + 777);
                expect (a.r.state (1, 0) == ClipState::Playing);
                expectEquals (a.r.length (1, 0), a.r.length (0, 0));
                check (a, at, "no jump at the press, the late close, the fold or any wrap");
                expectLessThan (clipMaxStep (a.r.copyClip (1, 0)), kPop, "the folded clip has no jump");
                expectEquals (a.r.callbackAllocations, 0LL);
            }
        }

        {
            // The take's buffer is shrunk to the loop soon after the close (compaction), and what
            // plays is crossfaded from the old buffer to the new one. They hold the same audio: the
            // two fades must be complements, or the loop swells and then drops back at the end.
            beginTest ("a loop that plays on keeps its level while its buffer is replaced under it");
            AudioRig a (false);
            a.r.source = [] (int64_t, int) { return 0.25f; };
            a.run (4800);
            a.r.cycle (0, 0);
            a.step();
            a.run (kTake - 1);
            a.r.cycle (0, 0);
            a.step();
            const auto* recorded = a.r.slot (0, 0).audio.load();
            a.run (250);   // the loop has faded in
            expect (a.r.slot (0, 0).audio.load() == recorded, "(not replaced yet)");
            const auto at = a.mark();
            a.run (kTake * 3);
            expect (a.r.slot (0, 0).audio.load() != recorded, "the buffer was replaced meanwhile");
            const auto [lowest, highest] = std::minmax_element (a.out.begin() + (std::ptrdiff_t) at, a.out.end());
            expectWithinAbsoluteError (*lowest, 0.25f, 2.0e-6f, "never below the loop's level");
            expectWithinAbsoluteError (*highest, 0.25f, 2.0e-6f, "never above it");
            expectEquals (a.r.callbackAllocations, 0LL);
        }

        for (const int into : { -1, 30, 100, 200 })
        {
            beginTest (into < 0 ? juce::String ("undo while overdubbing, then redo: the layer that comes back has an end, not a cut")
                                : "undo " + juce::String (into) + " samples into an overdub's fade-out, then redo: the layer has its whole end");
            AudioRig a (false);
            a.r.cycle (0, 0);
            a.step();
            a.run (kTake);
            a.r.cycle (0, 0);
            a.step();
            a.run (kTake + 3000);
            const auto take = a.r.copyClip (0, 0);
            a.r.post (Command::Type::Overdub, 0, 0);
            a.step();
            a.run (kTake / 3);
            if (into >= 0)
            {
                a.r.post (Command::Type::Overdub, 0, 0);
                a.step();
                a.run (into);
            }
            const auto at = a.mark();
            a.r.post (Command::Type::Undo, 0, 0);
            a.step();
            expect (a.r.state (0, 0) == ClipState::Playing, "the undo ends the overdub at once");
            a.run (kTake);
            expectEquals (a.r.slot (0, 0).layerCount.load(), 1);
            expect (a.r.copyClip (0, 0) == take, "the take is back, sample for sample");
            expect (a.r.slot (0, 0).canRedo.load());
            a.r.post (Command::Type::Redo, 0, 0);
            a.step();
            a.run (kTake * 2);
            expectEquals (a.r.slot (0, 0).layerCount.load(), 2);
            expectLessThan (clipMaxStep (a.r.copyClip (0, 0)), kPop, "the layer that came back ends on its fade");
            expectLessThan (a.maxStep (at, a.mark()), kPop, "nothing jumps at the undo, the redo or on the passes after it");
            expectEquals (a.r.callbackAllocations, 0LL);
        }

        // A steady level shows what a sine's zero crossings can hide: the start of a take closed
        // late holds the wrapped overshoot and the take's own fade-in, and the two must sum to the
        // level that was played, with no dip between them.
        struct LateTake { int64_t start, late; const char* what; };
        for (const auto& take : { LateTake { kTake * 3 / 10, kTake / 2, "started 0.3 loops in, closed 0.5 loops late" },
                                  LateTake { 10, kTake / 5, "started 10 samples in, closed 0.2 loops late" },
                                  LateTake { 0, kTake / 5, "started on the loop start, closed 0.2 loops late" },
                                  LateTake { 0, 100, "started on the loop start, closed 100 samples late" },
                                  LateTake { 5000, 5000, "closed where its overshoot reaches its start" },
                                  LateTake { 5000, 5100, "closed 100 samples after its overshoot reaches its start" } })
        {
            beginTest (juce::String ("a take closed late keeps one level through its start: ") + take.what);
            AudioRig a (false);
            a.r.source = [] (int64_t, int) { return 0.25f; };
            a.run (4800);
            a.r.cycle (0, 0);
            a.step();                              // the transport starts: position 0
            a.run (kTake - 1);
            a.r.cycle (0, 0);                      // track 1: the scene's loop, kTake long
            a.step();
            a.r.post (Command::Type::Select, 1, 0);
            a.run (kTake * 2 - 1 + take.start);
            a.r.cycle (1, 0);                      // track 2 starts `start` into the loop ...
            a.step();
            a.run (kTake + take.late - take.start - 1);
            a.r.cycle (1, 0);                      // ... and is closed `late` past the loop end
            a.step();
            expect (a.r.state (1, 0) == ClipState::Playing);
            a.run (kTake * 2);
            expect (! a.r.slot (1, 0).wrapPending.load() && ! a.r.slot (1, 0).capturing.load());
            expectEquals (a.r.length (1, 0), (int64_t) kTake);
            const auto clip = a.r.copyClip (1, 0);
            const auto [lowest, highest] = std::minmax_element (clip.begin(), clip.end());
            expectWithinAbsoluteError (*lowest, 0.25f, 1.0e-6f, "no dip anywhere in the loop");
            expectWithinAbsoluteError (*highest, 0.25f, 1.0e-6f, "nothing stacked anywhere in the loop");
            expectEquals (a.r.callbackAllocations, 0LL);
        }
    }
};

static AudioLoopClicksTest audioLoopClicksTest;
