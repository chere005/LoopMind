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
    explicit AudioRig (bool monitor, double rate = 48000.0, double maxClip = 20.0) : r (rate, maxClip)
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
            // (the app's message thread services the engine on a timer, not after every callback)
            if (! r.autoService && ++blocksRun % serviceEvery == 0)
                r.engine->service();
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
    int serviceEvery = 1;   // with r.autoService off: service() after every n-th block
    int blocksRun = 0;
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

        // The overshoot of a late close is folded into the loop start by the message thread, some
        // time after the close. A take closed just before the loop end wraps first: its start
        // plays the overshoot from where it was recorded, as the fold will have it, and goes on
        // in the folded buffer when that is installed (the same samples: no crossfade).
        struct LateWrap { int64_t start, before; int latency; int serviceEvery; bool monitor; const char* what; };
        for (const auto& v : { LateWrap { kTake * 6 / 10, 100, 0, 16, false, "started 0.6 loops in, closed 100 samples before the loop end" },
                               LateWrap { kTake * 6 / 10, 100, 138, 16, false, "the same with 138 samples of latency" },
                               LateWrap { kTake * 6 / 10, 100, 138, 16, true, "the same, monitored" },
                               LateWrap { kTake * 9 / 10, 20, 276, 40, false, "started 0.9 loops in, closed 20 samples before the loop end, 276 samples of latency" },
                               LateWrap { kTake * 7 / 10, 3000, 138, 100, false, "closed 3000 samples before the loop end, serviced every 133 ms" } })
        {
            beginTest (juce::String ("a take closed late whose loop wraps before its fold is installed: ") + v.what);
            std::vector<float> heard[2];
            for (const int pass : { 0, 1 })   // 0: serviced after every block
            {
                AudioRig a (v.monitor);
                a.r.autoService = false;
                a.serviceEvery = pass == 0 ? 1 : v.serviceEvery;
                a.r.post (Command::Type::SetDeviceLatency, 0, 0, v.latency / 2, 0.0, v.latency - v.latency / 2);
                a.step();
                a.r.cycle (0, 0);
                a.step();                              // the transport starts: position 0
                a.run (kTake - 1);
                a.r.cycle (0, 0);                      // track 1: the scene's loop, kTake long
                a.step();
                a.r.post (Command::Type::Select, 1, 0);
                a.run (kTake * 2 - 1 + v.start);
                const auto at = a.mark();
                a.r.cycle (1, 0);                      // track 2 starts `start` into the loop ...
                a.step();
                a.run (kTake * 2 - v.before - v.start - 1);
                a.r.cycle (1, 0);                      // ... and is closed `before` the end of the next loop
                a.step();
                expect (a.r.state (1, 0) == ClipState::Playing);
                expectEquals (a.r.length (1, 0), (int64_t) kTake);
                a.run (kTake * 3);
                expect (! a.r.slot (1, 0).wrapPending.load() && ! a.r.slot (1, 0).capturing.load(), "the fold was installed");
                expectLessThan (a.maxStep (at, a.mark()), kPop, "no jump at the wrap or when the fold is installed");
                expectLessThan (clipMaxStep (a.r.copyClip (1, 0)), kPop, "the folded clip has no jump");
                expectEquals (a.r.callbackAllocations, 0LL);
                heard[pass].assign (a.out.begin() + (std::ptrdiff_t) at, a.out.end());
            }
            expect (Rig::same (heard[0], heard[1]), "whenever the fold is installed, the loop sounds the same");
        }
        for (const bool all : { false, true })
        {
            beginTest (juce::String ("a take closed late and stopped in its start before the fold is installed: ") + (all ? "Stop All" : "its track stopped"));
            AudioRig a (false);
            a.r.autoService = false;
            a.serviceEvery = 1000000;                  // the message thread is busy all the while
            a.r.post (Command::Type::SetDeviceLatency, 0, 0, 69, 0.0, 69);
            a.step();
            a.r.engine->service();
            a.r.cycle (0, 0);
            a.step();
            a.run (kTake - 1);
            a.r.cycle (0, 0);
            a.step();
            a.r.engine->service();
            a.r.post (Command::Type::Select, 1, 0);
            a.run (kTake * 2 - 1 + kTake * 6 / 10);
            const auto at = a.mark();
            a.r.cycle (1, 0);
            a.step();
            a.run (kTake * 2 - 100 - kTake * 6 / 10 - 1);
            a.r.cycle (1, 0);                          // closed 100 samples before the loop end
            a.step();
            a.run (100 + 1000);                        // 1000 samples into the loop start: the overshoot plays
            expect (a.r.slot (1, 0).wrapPending.load(), "(not folded yet)");
            a.r.post (all ? Command::Type::StopAll : Command::Type::StopTrack, 1);
            a.step();
            a.run (2000);
            expectLessThan (a.maxStep (at, a.mark()), kPop, "the loop fades out with the overshoot it played");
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

        {
            beginTest ("an overdub whose fade-out runs over the loop end: undo and redo to the sample");
            AudioRig a (false);
            a.r.cycle (0, 0);
            a.step();
            a.run (kTake - 1);
            a.r.cycle (0, 0);
            a.step();
            a.run (kTake - 1 + kTake / 2);
            const auto orig = a.r.copyClip (0, 0);
            a.r.post (Command::Type::Overdub, 0, 0);
            a.step();
            a.run (kTake / 2 - 100 - 1);     // ends 100 samples before the loop end
            a.r.post (Command::Type::Overdub, 0, 0);
            a.step();
            a.run (2000);
            const auto dubbed = a.r.copyClip (0, 0);
            expect (dubbed[50] != orig[50], "fade wrapped");
            expect (dubbed[200] == orig[200], "fade over");
            expectLessThan (clipMaxStep (dubbed), kPop, "dubbed");
            a.r.post (Command::Type::Undo, 0, 0);
            a.step();
            a.run (2000);
            expect (a.r.copyClip (0, 0) == orig, "undo exact");
            a.r.post (Command::Type::Redo, 0, 0);
            a.step();
            a.run (2000);
            expect (a.r.copyClip (0, 0) == dubbed, "redo exact");
            expectEquals (a.r.callbackAllocations, 0LL);
        }
        for (const int lat : { 0, 138 })
        {
            beginTest ("Tempo mode, takes closed late, by Stop on the bar and by another scene, and an overdub on a fractional bar; latency " + juce::String (lat));
            AudioRig a (false);
            a.r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
            a.r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
            a.r.post (Command::Type::SetTempo, 0, 0, 0, 133.0);
            a.r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Bar);
            a.r.post (Command::Type::TransportPlay);
            a.step();
            const auto bar = (int64_t) (48000.0 * 60.0 / 133.0 * 4.0);
            a.r.cycle (0, 0);
            a.run (bar * 2 + bar * 3 / 10);    // recording from bar 1; 1.3 bars in: closes late at 1 bar
            a.r.cycle (0, 0);
            a.step();
            expect (a.r.state (0, 0) == ClipState::Playing);
            a.run (bar * 2);
            expectLessThan (clipMaxStep (a.r.copyClip (0, 0)), kPop, "late close in tempo mode");

            a.r.cycle (1, 0);
            a.run (bar + bar * 6 / 10);
            a.r.post (Command::Type::StopTrack, 1);
            a.step();
            a.run (bar * 2);
            expect (a.r.state (1, 0) == ClipState::Stopped, "stopped");
            expectLessThan (clipMaxStep (a.r.copyClip (1, 0)), kPop, "stop track while recording");

            a.r.cycle (2, 0);
            a.run (bar * 2 + bar * 4 / 10);
            expect (a.r.state (2, 0) == ClipState::Recording, "rec");
            a.r.cycle (3, 1);                  // a take in another scene ends this one now
            a.step();
            a.run (bar * 3);
            expect (a.r.state (2, 0) == ClipState::Stopped, "forced");
            expectLessThan (clipMaxStep (a.r.copyClip (2, 0)), kPop, "forced end");
            const auto at = a.mark();
            a.r.cycle (3, 1);
            a.run (bar * 4);
            expectLessThan (clipMaxStep (a.r.copyClip (3, 1)), kPop, "fractional bar take");
            a.r.post (Command::Type::Overdub, 3, 1);
            a.step();
            a.run (bar / 3);
            a.r.post (Command::Type::Overdub, 3, 1);
            a.step();
            a.run (bar * 3);
            expectLessThan (clipMaxStep (a.r.copyClip (3, 1)), kPop, "fractional overdub");
            expectLessThan (a.maxStep (at, a.mark()), kPop, "heard");
            expectEquals (a.r.callbackAllocations, 0LL);
        }
        for (const int lat : { 0, 138 })
        {
            beginTest ("a take that ends because its buffer is full; latency " + juce::String (lat));
            AudioRig a (false, 48000.0, 1.0);
            a.r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
            a.step();
            a.r.cycle (0, 0);
            a.step();
            a.run (60000);
            expect (a.r.state (0, 0) == ClipState::Playing, "closed");
            expectLessThan (clipMaxStep (a.r.copyClip (0, 0)), kPop, "capacity");
            expectEquals (a.r.callbackAllocations, 0LL);
        }
        // The buffer runs full while a sustained sound records: the take closes itself, in whole
        // bars (or whole lengths of the scene) where there are any, so later than its loop end.
        for (const int lat : { 0, 138, 600 })
            for (const bool monitor : { false, true })
                for (const int kind : { 0, 1, 2, 3 })
                {
                    static const char* const names[] { "Tempo mode, whole bars", "Tempo mode, a bar longer than the buffer",
                                                       "Free mode, beside a shorter loop", "Free mode, beside a loop as long as the buffer" };
                    beginTest ("a take that ends because its buffer is full: " + juce::String (names[kind]) + "; latency "
                               + juce::String (lat) + (monitor ? " (monitor on)" : " (monitor off)"));
                    const double seconds = kind == 0 ? 5.0 : kind == 1 ? 1.0 : 2.0;
                    AudioRig a (monitor, 48000.0, seconds);
                    const auto capacity = (int64_t) (seconds * 48000.0);
                    if (kind != 3)
                        a.r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
                    a.step();
                    int track = 0;
                    if (kind < 2)
                    {
                        a.r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
                        a.r.post (Command::Type::SetTempo, 0, 0, 0, 133.0);
                        a.r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Bar);
                        a.r.post (Command::Type::TransportPlay);
                        a.step();
                    }
                    else
                    {
                        a.r.cycle (0, 0);
                        a.step();
                        a.run (kind == 2 ? kTake : capacity - 50);
                        a.r.cycle (0, 0);
                        a.step();
                        a.run (3000);
                        expect (a.r.state (0, 0) == ClipState::Playing, "the first loop");
                        track = 1;
                        // (with latency the scene's length no longer fits in before the buffer is full)
                        a.r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
                        a.step();
                    }
                    const auto at = a.mark();
                    a.r.cycle (track, 0);
                    a.step();
                    a.run (capacity * 3 + 20000);
                    expect (a.r.state (track, 0) == ClipState::Playing, "closed");
                    const auto clip = a.r.copyClip (track, 0);
                    expectLessThan (clipMaxStep (clip), kPop, "the loop runs from its end into its start without a jump");
                    // (the sine passes through zero in a sample or two: a longer silence is a hole)
                    int quiet = 0, longest = 0;
                    for (const auto v : clip)
                        longest = std::max (longest, quiet = std::abs (v) < 1.0e-4f ? quiet + 1 : 0);
                    // (beside a loop as long as the buffer, the part of it before the press stays silent)
                    expectLessThan (longest, kind == 3 ? 3001 : 16, "no part of the loop is left unrecorded");
                    expectLessThan (a.maxStep (at, a.mark()), monitor ? kPop * 1.5f : kPop, "heard");
                    expectEquals (a.r.callbackAllocations, 0LL);
                }
        // A take or an overdub is stopped and something starts again before its end has all
        // arrived (the record latency and the 5 ms fade): the end is still recorded, in place.
        for (const int lat : { 0, 138 })
            for (const int how : { 0, 1, 2, 3, 4 })
                for (const int after : { 1, 60, 200, 330 })
                {
                    static const char* const names[] { "Stop All while recording, then another take",
                                                       "Stop All while recording, then the same loop played",
                                                       "the track stopped while recording, then its loop played",
                                                       "Stop All while overdubbing, then the same loop played",
                                                       "the track stopped while overdubbing, then its loop played" };
                    beginTest (juce::String (names[how]) + " " + juce::String (after) + " samples later; latency " + juce::String (lat));
                    AudioRig a (false);
                    a.r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
                    a.step();
                    a.r.cycle (0, 0);
                    a.step();
                    a.run (kTake - 1);
                    if (how >= 3)
                    {
                        a.r.cycle (0, 0);
                        a.step();
                        a.run (kTake + 5000);
                        a.r.post (Command::Type::Overdub, 0, 0);
                        a.step();
                        a.run (kTake / 2);
                    }
                    const auto at = a.mark();
                    a.r.post (how == 2 || how == 4 ? Command::Type::StopTrack : Command::Type::StopAll, 0);
                    a.step();
                    a.run (after - 1);
                    a.r.cycle (how == 0 ? 1 : 0, 0);
                    a.step();
                    a.run (kTake * 3);
                    const auto clip = a.r.copyClip (0, 0);
                    expectEquals ((int) clip.size(), (int) a.r.length (0, 0));
                    expectLessThan (clipMaxStep (clip), kPop, "the loop has no jump");
                    int quiet = 0, longest = 0;
                    for (const auto v : clip)
                        longest = std::max (longest, quiet = std::abs (v) < 1.0e-4f ? quiet + 1 : 0);
                    expectLessThan (longest, 16, "no part of the loop is left unrecorded");
                    expectLessThan (a.maxStep (at, a.mark()), kPop, "heard");
                    expect (! a.r.slot (0, 0).capturing.load(), "settled");
                    expectEquals (a.r.callbackAllocations, 0LL);
                }

        // The same on a loop that is no whole number of samples long (halved: 15000.5): the end of
        // its overdub goes on where it was on the new timeline, to the sample.
        for (const int lat : { 0, 138 })
            for (const int rounds : { 2, 3, 4, 5 })
                for (const int after : { 60, 200 })
                {
                    beginTest ("Stop All while a halved loop is overdubbed in round " + juce::String (rounds) + ", another loop played "
                               + juce::String (after) + " samples later; latency " + juce::String (lat));
                    AudioRig a (false);
                    a.r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
                    a.step();
                    a.r.cycle (0, 0);
                    a.step();
                    a.run (30000);
                    a.r.cycle (0, 0);
                    a.step();
                    a.run (5000);
                    a.r.cycle (1, 0);
                    a.step();
                    a.run (30000);
                    a.r.cycle (1, 0);
                    a.step();
                    a.run (40000);
                    a.r.post (Command::Type::Halve, 0, 0);
                    a.step();
                    a.run (40000);
                    expectEquals (a.r.length (0, 0), (int64_t) 15001);
                    // (the loop plays from the timeline's start: its rounds begin at k * 15000.5)
                    a.r.post (Command::Type::StopAll);
                    a.step();
                    a.run (2000);
                    a.r.cycle (0, 0);
                    a.step();
                    a.run (15000 * rounds + 3000);
                    a.r.post (Command::Type::Overdub, 0, 0);
                    a.step();
                    a.run (4000);
                    a.r.post (Command::Type::StopAll);
                    a.step();
                    a.run (after - 1);
                    a.r.cycle (1, 0);
                    a.step();
                    a.run (kTake);
                    expect (! a.r.slot (0, 0).capturing.load(), "settled");
                    expectLessThan (clipMaxStep (a.r.copyClip (0, 0)), kPop, "the layer's end has no sample written twice or left out");
                    expectEquals (a.r.callbackAllocations, 0LL);
                }

        // A loop stopped and started again while it still fades out (5 ms): it comes back on its
        // fade-in alone, in every device buffer that follows.
        for (const int gap : { 100, 200, 226, 239 })
            for (const int block : { 64, 128, 512 })
                for (const int phase : { 0, 109, 218, 327 })   // (where in its cycle the sine is then)
            {
                beginTest ("a playing loop stopped by another scene and launched again " + juce::String (gap)
                           + " samples later; device buffer " + juce::String (block) + ", " + juce::String (phase));
                AudioRig a (false);
                a.r.engine->setSceneSwitch (SceneSwitch::Immediate);
                a.r.engine->trackParams (0).volume.store (3.0f);   // (a loud loop: 0.45)
                a.r.cycle (1, 1);                  // scene 2: a loop on another track
                a.step();
                a.run (9000);
                a.r.cycle (1, 1);
                a.step();
                a.run (3000);
                a.r.cycle (0, 0);                  // scene 1: the loop
                a.step();
                a.run (kTake - 1);
                a.r.cycle (0, 0);
                a.step();
                a.run (kTake + 7000 + phase);
                const auto from = a.mark();
                a.r.cycle (1, 1);                  // scene 2 takes over: the loop stops, fading out
                a.step();
                expect (a.r.state (0, 0) == ClipState::Stopped, "stopped");
                expect (a.r.state (1, 1) == ClipState::Playing, "the other scene plays");
                a.run (gap - 1);
                a.r.cycle (0, 0);                  // ... and comes back before that fade is over
                a.r.block (block);
                a.out.insert (a.out.end(), a.r.out[0].begin(), a.r.out[0].begin() + block);
                a.run (kTake);
                expect (a.r.state (0, 0) == ClipState::Playing, "playing");
                expectLessThan (a.maxStep (from, a.mark()), 0.012f, "heard");   // (it steps by 0.0065 on its own)
                expectEquals (a.r.callbackAllocations, 0LL);
            }

        // Stop All while a take records, then a start before the take's end has all arrived: the
        // timeline starts again at 0. An overdub that ended earlier on another loop is over: its
        // place on the old timeline does not record again when the new one comes by it.
        for (const int lat : { 0, 138 })
        {
            beginTest ("an overdub that has ended stays ended after Stop All and a start at once; latency " + juce::String (lat));
            AudioRig a (false);
            a.r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
            a.step();
            a.r.cycle (1, 0);
            a.step();
            a.run (kTake - 1);
            a.r.cycle (1, 0);
            a.step();
            a.run (5000);
            a.r.post (Command::Type::Overdub, 1, 0);
            a.step();
            a.run (4000);
            a.r.post (Command::Type::Overdub, 1, 0);
            a.step();
            a.run (kTake);
            expect (! a.r.slot (1, 0).capturing.load(), "the overdub is over");
            const auto before = a.r.copyClip (1, 0);
            a.r.cycle (0, 0);
            a.step();
            a.run (3000);
            a.r.post (Command::Type::StopAll);
            a.step();
            a.run (59);
            a.r.cycle (1, 0);
            a.step();
            a.run (kTake * 3);       // (past where the overdub was on the old timeline)
            expect (a.r.state (1, 0) == ClipState::Playing, "playing");
            expect (a.r.copyClip (1, 0) == before, "nothing more is recorded into the loop");
            expectEquals (a.r.callbackAllocations, 0LL);
        }

        // Halve and Double: the loop gets a new end. A sustained sound runs over it without a jump,
        // wherever the loop plays when the length changes and however soon after the take.
        for (const int lat : { 0, 138 })
            for (const int64_t at : { (int64_t) 50, (int64_t) 5000, kTake / 2 - 100, kTake / 2 + 50, kTake / 2 + 5000, kTake - 100, (int64_t) -1 })
            {
                beginTest ("Halve with the loop " + (at < 0 ? juce::String ("stopped") : "playing at " + juce::String (at))
                           + "; latency " + juce::String (lat));
                AudioRig a (false);
                a.r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
                a.step();
                a.r.cycle (0, 0);
                a.step();
                a.run (kTake - 1);
                a.r.cycle (0, 0);
                a.step();
                a.run (kTake - 1 + (at < 0 ? 5000 : at));
                const auto from = a.mark();
                if (at < 0)
                {
                    a.r.post (Command::Type::StopTrack, 0);
                    a.step();
                    a.run (100);                   // (the loop still fades out)
                }
                a.r.post (Command::Type::Halve, 0, 0);
                a.step();
                a.run (2000);
                if (at < 0)
                    a.r.cycle (0, 0);
                a.run (kTake * 2);
                expectEquals (a.r.length (0, 0), (int64_t) ((kTake + 1) / 2));
                expectLessThan (clipMaxStep (a.r.copyClip (0, 0)), kPop, "the halved loop runs from its end into its start");
                expectLessThan (a.maxStep (from, a.mark()), kPop, "heard");
                expectEquals (a.r.callbackAllocations, 0LL);
            }
        for (const int lat : { 0, 138 })
            for (const int how : { 0, 1, 2 })
                for (const int after : { 1, 100, 300 })
                {
                    static const char* const names[] { "Halve", "Double", "Halve, then Double," };
                    beginTest (juce::String (names[how]) + " " + juce::String (after) + " samples after the take is closed; latency " + juce::String (lat));
                    AudioRig a (false);
                    a.r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
                    a.step();
                    const auto from = a.mark();
                    a.r.cycle (0, 0);
                    a.step();
                    a.run (kTake - 1);
                    a.r.cycle (0, 0);
                    a.step();
                    a.run (after - 1);
                    if (how != 1)
                        a.r.post (Command::Type::Halve, 0, 0);
                    a.step();
                    a.run (1000);
                    if (how != 0)
                    {
                        const auto was = a.r.length (0, 0);
                        for (int tries = 0; tries < 50 && a.r.length (0, 0) == was; ++tries)
                        {
                            a.r.engine->doubleClipLength (0, 0);   // (refused while the take's end still records)
                            a.run (64);
                        }
                    }
                    a.run (kTake * 3);
                    expectEquals (a.r.length (0, 0), how == 0 ? (kTake + 1) / 2 : how == 1 ? kTake * 2 : kTake);
                    expectLessThan (clipMaxStep (a.r.copyClip (0, 0)), kPop, "the loop runs from its end into its start");
                    expectLessThan (a.maxStep (from, a.mark()), kPop, "heard");
                    expect (! a.r.slot (0, 0).capturing.load(), "settled");
                    expectEquals (a.r.callbackAllocations, 0LL);
                }
        for (const bool halveFirst : { false, true })
        {
            beginTest (juce::String ("Tempo mode, a bar that is no whole number of samples: ") + (halveFirst ? "Halve, then Double" : "Double"));
            AudioRig a (false);
            a.r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
            a.r.post (Command::Type::SetTempo, 0, 0, 0, 101.0);   // a bar of 114059.41 samples
            a.r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Bar);
            a.r.post (Command::Type::TransportPlay);
            a.step();
            const auto bar = (int64_t) (48000.0 * 60.0 / 101.0 * 4.0);
            a.r.cycle (0, 0);
            a.run (bar + bar / 2);
            a.r.cycle (0, 0);
            a.run (bar * 2);
            expect (a.r.state (0, 0) == ClipState::Playing);
            const auto from = a.mark();
            if (halveFirst)
            {
                a.r.post (Command::Type::Halve, 0, 0);
                a.run (bar);
            }
            const auto before = a.r.length (0, 0);
            expect (a.r.engine->doubleClipLength (0, 0));
            a.run (bar * 4);
            expectGreaterThan (a.r.length (0, 0), before + before / 2);
            const auto clip = a.r.copyClip (0, 0);
            expectLessThan (clipMaxStep (clip), kPop, "the loop has no jump");
            expectLessThan (a.maxStep (from, a.mark()), kPop, "heard");
        }

        // A loop that is no whole number of samples long repeats its last sample now and then. An
        // overdub that runs over the loop end writes that sample once, not twice.
        for (const int lat : { 0, 138 })
            for (const bool halved : { false, true })
            {
                beginTest (juce::String ("an overdub over the end of a loop that is no whole number of samples long: ")
                           + (halved ? "a halved free loop" : "a bar at 101 bpm") + "; latency " + juce::String (lat));
                AudioRig a (false);
                a.r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
                int64_t unit = 30001 / 2;
                if (halved)
                {
                    a.step();
                    a.r.cycle (0, 0);
                    a.step();
                    a.run (30000);
                    a.r.cycle (0, 0);
                    a.step();
                    a.run (40000);
                    a.r.post (Command::Type::Halve, 0, 0);   // 15000.5 samples
                    a.step();
                    a.run (40000);
                }
                else
                {
                    a.r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
                    a.r.post (Command::Type::SetTempo, 0, 0, 0, 101.0);   // a bar of 114059.41 samples
                    a.r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Bar);
                    a.r.post (Command::Type::TransportPlay);
                    a.step();
                    unit = (int64_t) (48000.0 * 60.0 / 101.0 * 4.0);
                    a.r.cycle (0, 0);
                    a.run (unit + unit / 2);
                    a.r.cycle (0, 0);
                    a.run (unit * 2);
                }
                expect (a.r.state (0, 0) == ClipState::Playing);
                expectLessThan (clipMaxStep (a.r.copyClip (0, 0)), kPop, "the take");
                const auto from = a.mark();
                a.r.post (Command::Type::Overdub, 0, 0);
                a.step();
                a.run (unit * 5 + unit / 3);       // over the loop end five times
                a.r.post (Command::Type::Overdub, 0, 0);
                a.step();
                a.run (unit * 3);
                expect (a.r.state (0, 0) == ClipState::Playing);
                expectLessThan (clipMaxStep (a.r.copyClip (0, 0)), kPop, "the layer has no jump at the loop end");
                expectLessThan (a.maxStep (from, a.mark()), kPop, "heard");
                expectEquals (a.r.callbackAllocations, 0LL);
            }

        // A take ended by a take in another scene before its first bar (or scene length) is full:
        // the loop is one unit long, and what was recorded of it ends on a fade, not on a cut.
        for (const int lat : { 0, 138 })
            for (const bool tempo : { false, true })
                for (const int64_t before : { 20000, 100, 0 })   // samples short of the full unit
                {
                    beginTest ("a take ended by another scene " + juce::String (before) + " samples before its first "
                               + (tempo ? "bar" : "scene length") + " is full; latency " + juce::String (lat));
                    AudioRig a (false);
                    a.r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
                    a.step();
                    int64_t unit = kTake;
                    if (tempo)
                    {
                        a.r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
                        a.r.post (Command::Type::SetTempo, 0, 0, 0, 133.0);
                        a.r.post (Command::Type::TransportPlay);
                        a.step();
                        unit = (int64_t) (48000.0 * 60.0 / 133.0 * 4.0);
                    }
                    else
                    {
                        a.r.cycle (0, 0);
                        a.step();
                        a.run (kTake - 1);
                        a.r.cycle (0, 0);
                        a.step();
                        a.run (kTake + 1000);   // the take starts 1000 into the scene's loop
                    }
                    const auto at = a.mark();
                    a.r.cycle (1, 0);
                    a.step();
                    a.run (unit - (tempo ? 0 : 1000) - before - 1);
                    expect (a.r.state (1, 0) == ClipState::Recording, "recording");
                    a.r.cycle (2, 1);
                    a.step();
                    a.run (20000);
                    expect (a.r.state (1, 0) == ClipState::Stopped, "ended");
                    expectLessThan (clipMaxStep (a.r.copyClip (1, 0)), kPop, "the take's end fades");
                    expectLessThan (a.maxStep (at, a.mark()), kPop, "heard");
                    expectEquals (a.r.callbackAllocations, 0LL);
                }
        {
            beginTest ("an overdub started inside the fold of the take it lies on, then undone");
            AudioRig a (false);
            a.r.cycle (0, 0);
            a.step();
            a.run (kTake - 1);
            a.r.cycle (0, 0);
            a.step();
            a.run (99);
            a.r.post (Command::Type::Overdub, 0, 0);
            a.step();
            a.run (kTake / 2);
            a.r.post (Command::Type::Overdub, 0, 0);
            a.step();
            a.run (2000);
            expectEquals (a.r.slot (0, 0).layerCount.load(), 2);
            expectLessThan (clipMaxStep (a.r.copyClip (0, 0)), kPop, "dubbed");
            a.r.post (Command::Type::Undo, 0, 0);
            a.step();
            a.run (2000);
            expectEquals (a.r.slot (0, 0).layerCount.load(), 1);
            expectLessThan (clipMaxStep (a.r.copyClip (0, 0)), kPop, "undone");
            expectEquals (a.r.callbackAllocations, 0LL);
        }
    }
};

static AudioLoopClicksTest audioLoopClicksTest;
