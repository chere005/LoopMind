// Looping a played instrument: no sounding note is ever cut on a jump (a click or pop), a note
// held across the loop end keeps sounding into the loop start, and an earlier note-off never
// ends a newer note of the same pitch. These render the instrument track through the engine.

#include "TestRig.h"
#include "instruments/Instrument.h"

#include <juce_core/juce_core.h>
#include <cmath>

namespace
{
using namespace lmtest;
const juce::String kCategory = "Instruments";

/** A sine organ: every note is one sine with a 5 ms attack and a 30 ms release, so nothing it
    plays has a sample-to-sample step above amplitude * 2 pi f / rate. Any larger step in the
    engine's output is a cut. */
class SineKeys final : public Instrument
{
public:
    SineKeys() : Instrument (0) {}

    void prepare (double rate, int) override
    {
        sr = rate;
        panic();
    }
    int activeVoices() const noexcept override
    {
        int n = 0;
        for (const auto& v : voices)
            n += v.active && v.held ? 1 : 0;
        return n;
    }
    void panic() noexcept override
    {
        for (auto& v : voices)
            v = {};
    }

protected:
    void noteOn (int note, float) noexcept override
    {
        Voice* free = &voices[0];
        for (auto& v : voices)
            if (! v.active)
            {
                free = &v;
                break;
            }
        *free = {};
        free->active = free->held = true;
        free->note = note;
        free->inc = 440.0 * std::exp2 ((note - 69) / 12.0) / sr;
    }
    void noteOff (int note) noexcept override
    {
        for (auto& v : voices)
            if (v.active && v.note == note)
                v.held = false;
    }
    void sustainChanged (bool) noexcept override {}
    void renderBlock (float* left, float* right, int n) noexcept override
    {
        std::fill (left, left + n, 0.0f);
        std::fill (right, right + n, 0.0f);
        const auto attack = (float) (1.0 / (0.005 * sr));
        const auto release = (float) (1.0 / (0.03 * sr));
        for (auto& v : voices)
        {
            if (! v.active)
                continue;
            for (int i = 0; i < n; ++i)
            {
                v.env = v.held ? std::min (1.0f, v.env + attack) : std::max (0.0f, v.env - release);
                const auto x = kAmplitude * v.env * (steady ? 1.0f : (float) std::sin (juce::MathConstants<double>::twoPi * v.phase));
                v.phase += v.inc;
                v.phase -= std::floor (v.phase);
                left[i] += x;
                right[i] += x;
            }
            if (! v.held && v.env <= 0.0f)
                v.active = false;
        }
    }

public:
    static constexpr float kAmplitude = 0.15f;
    bool steady = false;   // a level instead of a sine: shows a dip that a sine's zero crossings can hide

private:
    struct Voice
    {
        bool active = false, held = false;
        int note = -1;
        double phase = 0.0, inc = 0.0;
        float env = 0.0f;
    };
    std::array<Voice, 8> voices {};
    double sr = 48000.0;
};

/** Larger than anything the sines above can step by (a few voices at once), far below a cut. */
constexpr float kPop = 0.03f;

struct KeysRig
{
    explicit KeysRig (double rate = 48000.0, double maxClip = 20.0) : r (rate, maxClip)
    {
        r.source = [] (int64_t, int) { return 0.0f; };
        r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
        r.post (Command::Type::SetCountIn, 0, 0, 0);
        r.post (Command::Type::SetMetronome, 0, 0, 0);
        r.post (Command::Type::Select, 0, 0);
        r.block (64);
    }

    void key (uint8_t status, int note, int velocity = 100)
    {
        const uint8_t m[3] { status, (uint8_t) note, (uint8_t) velocity };
        r.engine->pushKeyboardMidi (7, m, 3);
    }

    /** Run `samples` in 64-sample blocks, keeping the left output. */
    void run (int64_t samples)
    {
        for (int64_t done = 0; done < samples;)
        {
            const auto n = (int) std::min<int64_t> (blockSize, samples - done);
            r.block (n);
            // (the app's message thread services the engine on a timer, not after every callback)
            if (! r.autoService && ++blocksRun % serviceEvery == 0)
                r.engine->service();
            out.insert (out.end(), r.out[0].begin(), r.out[0].begin() + n);
            done += n;
        }
    }
    /** One block that applies posted commands: kept in the output like the rest. */
    void step (int n = 1) { run (n); }

    size_t mark() const { return out.size(); }

    float maxStep (size_t from, size_t to) const
    {
        float step = 0.0f;
        for (size_t i = std::max<size_t> (from, 1); i < std::min (to, out.size()); ++i)
            step = std::max (step, std::abs (out[i] - out[i - 1]));
        return step;
    }

    float rms (size_t from, size_t to) const
    {
        double sum = 0.0;
        for (size_t i = from; i < to; ++i)
            sum += (double) out[i] * out[i];
        return to > from ? (float) std::sqrt (sum / (double) (to - from)) : 0.0f;
    }

    Rig r;
    std::vector<float> out;
    int blockSize = 64;
    int serviceEvery = 1;   // with r.autoService off: service() after every n-th block
    int blocksRun = 0;
};

float clipRms (const std::vector<float>& clip, size_t from, size_t to)
{
    double sum = 0.0;
    for (size_t i = from; i < to && i < clip.size(); ++i)
        sum += (double) clip[i] * clip[i];
    return to > from ? (float) std::sqrt (sum / (double) (to - from)) : 0.0f;
}

float clipMaxStep (const std::vector<float>& clip)
{
    float step = clip.empty() ? 0.0f : std::abs (clip.front() - clip.back());   // the loop seam
    for (size_t i = 1; i < clip.size(); ++i)
        step = std::max (step, std::abs (clip[i] - clip[i - 1]));
    return step;
}
} // namespace

//==============================================================================
class PianoLoopClicksTest : public juce::UnitTest
{
public:
    PianoLoopClicksTest() : juce::UnitTest ("PianoLoopClicks", kCategory) {}

    void runTest() override
    {
        constexpr int64_t kSecond = 48000;

        beginTest ("a note held across the loop end keeps sounding into the loop start, with no jump at the wrap");
        {
            KeysRig k;
            k.r.engine->setTrackInstrument (0, std::make_unique<SineKeys>());
            k.step (64);
            k.r.cycle (0, 0);                     // record the first loop
            k.step();
            k.run (kSecond / 10);
            k.key (0x90, 45);                     // A2 from 0.1 s into the take ...
            k.run (kSecond - kSecond / 10 - 1);
            k.r.cycle (0, 0);                     // ... still held when the loop closes
            const auto closed = k.mark();
            k.step();
            const auto length = k.r.length (0, 0);
            expect (std::abs (length - kSecond) <= 64, "a one second loop");
            k.run (kSecond * 3 / 10);
            k.key (0x80, 45);                     // released 0.3 s after the loop end
            k.run (kSecond * 4);

            // the note's last 0.3 s is in the loop start (where the take itself was silent)
            const auto clip = k.r.copyClip (0, 0);
            const auto held = clipRms (clip, 10000, 40000);
            const auto start = clipRms (clip, 960, 4320);
            expectGreaterThan (held, 0.05f);
            expectGreaterThan (start, held * 0.5f, "the held note rings on over the wrap, it is not cut at the loop end");
            expectLessThan (clipMaxStep (clip), kPop, "the loop runs from its end into its start without a jump");
            expectLessThan (k.maxStep (closed, k.mark()), kPop, "no click at the wrap, the release or the tail's end");
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        beginTest ("a late close on a ringing note adds the overshoot to the loop start instead of cutting it");
        {
            KeysRig k;
            k.r.engine->setTrackInstrument (1, std::make_unique<SineKeys>());
            k.r.cycle (0, 0);                     // track 1 of 4 (no instrument) sets a 1 s scene loop
            k.step();
            k.run (kSecond - 1);
            k.r.cycle (0, 0);
            k.step();
            expect (std::abs (k.r.length (0, 0) - kSecond) <= 64);
            k.r.post (Command::Type::Select, 1, 0);
            k.step();
            // phase-locked take on the instrument track, from the next loop boundary
            const auto boundary = k.r.anchor (0, 0) + 2 * kSecond;
            while (k.r.pos() < boundary)
                k.run (std::min<int64_t> (64, boundary - k.r.pos()));
            k.r.cycle (1, 0);
            k.step();
            k.run (kSecond / 5);
            k.key (0x90, 45);                     // the take's own start stays silent
            k.run (kSecond * 4 / 5 + kSecond / 5);
            k.r.cycle (1, 0);                     // closed 0.2 s late: the note still rings, nothing new
            const auto closed = k.mark();
            k.step();
            k.run (kSecond / 10);
            k.key (0x80, 45);
            k.run (kSecond * 3);
            expectEquals (k.r.length (1, 0), kSecond);
            const auto clip = k.r.copyClip (1, 0);
            const auto held = clipRms (clip, 20000, 40000);
            expectGreaterThan (held, 0.05f);
            expectGreaterThan (clipRms (clip, 960, 8000), held * 0.5f, "the overshoot rings on in the loop start");
            expectLessThan (clipMaxStep (clip), kPop);
            expectLessThan (k.maxStep (closed, k.mark()), kPop);
        }

        beginTest ("pop detector: the wrap, stop, scene switches, undo and a changed instrument never jump");
        {
            KeysRig k;
            k.r.engine->setTrackInstrument (0, std::make_unique<SineKeys>());
            k.r.engine->setSceneSwitch (SceneSwitch::Immediate);
            k.step (64);
            k.key (0x90, 45);                     // a drone held before the take starts
            k.run (kSecond / 20 + 7);
            const auto checkFrom = [&k] { return k.mark(); };
            const auto check = [this, &k] (size_t from, const char* what)
            {
                expectLessThan (k.maxStep (from, k.mark()), kPop, what);
            };

            auto at = checkFrom();
            k.r.cycle (0, 0);                     // take 1 starts on a sounding note
            k.step();
            k.run (kSecond - 1);
            k.r.cycle (0, 0);                     // and closes on it
            k.step();
            k.run (kSecond / 2 + 333);
            check (at, "the take's start and end, the first wrap");

            at = checkFrom();
            k.r.cycle (0, 1);                     // recording scene 2 stops scene 1 mid-note
            k.step();
            k.run (kSecond * 7 / 10);
            k.r.cycle (0, 1);
            k.step();
            k.run (kSecond + 111);
            k.key (0x80, 45);
            k.run (kSecond);
            check (at, "a scene switch by a new take; the second scene's wraps");

            at = checkFrom();
            k.r.post (Command::Type::LaunchScene, 0, 0);   // immediate: scene 2 stops mid-loop
            k.step();
            k.run (kSecond * 6 / 10);
            check (at, "an immediate scene switch");

            at = checkFrom();
            k.r.post (Command::Type::Overdub, 0, 0);
            k.step();
            k.key (0x90, 52);                     // E3 over the loop's start
            k.run (kSecond * 8 / 10);
            k.key (0x80, 52);
            k.r.post (Command::Type::Overdub, 0, 0);
            k.step();
            k.run (kSecond / 3);
            k.r.post (Command::Type::Undo, 0, 0); // the layer leaves under the playhead
            k.step();
            k.run (kSecond);
            check (at, "an overdub, its end and undo");

            at = checkFrom();
            k.run (kSecond * 37 / 100);
            k.r.post (Command::Type::StopAll);
            k.step();
            k.run (kSecond / 2);
            check (at, "stop all, mid-note");

            at = checkFrom();
            k.key (0x90, 45);
            k.run (kSecond / 4 + 5);
            k.r.engine->setTrackInstrument (0, std::make_unique<SineKeys>());   // changed while sounding
            k.run (kSecond / 4);
            check (at, "a changed instrument");

            at = checkFrom();
            k.key (0x90, 50);
            k.run (kSecond / 4 + 9);
            k.r.engine->setTrackInstrument (0, nullptr);                         // removed while sounding
            k.run (kSecond / 4);
            check (at, "a removed instrument");
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        beginTest ("overlap: a same-pitch note struck again in an overdub is not cut by the earlier note-off");
        {
            KeysRig k;
            auto organ = createInstrument (InstrumentPresets::indexOf ("organ-jazz"));
            for (int m = 1; m < kInstrumentMacros; ++m)
                organ->setMacro (m, 0.0f);        // no percussion, key click, drive or rotor
            k.r.engine->setTrackInstrument (0, std::move (organ));
            k.step (64);
            k.r.cycle (0, 0);
            k.step();
            k.run (kSecond - 1);
            k.r.cycle (0, 0);                     // a silent one second loop
            k.step();
            k.run (kSecond / 10);
            k.r.post (Command::Type::Overdub, 0, 0);
            k.step();
            k.key (0x90, 57);                     // A3 on channel 1 ...
            k.run (kSecond / 5);
            k.key (0x91, 57);                     // ... struck again on channel 2 before its note-off
            k.run (kSecond / 5);
            const auto before = k.rms (k.mark() - (size_t) kSecond / 10, k.mark());
            k.key (0x80, 57);                     // the first note-off
            k.run (kSecond * 3 / 10);
            const auto after = k.rms (k.mark() - (size_t) kSecond / 5, k.mark());
            expectGreaterThan (before, 0.01f);
            expectGreaterThan (after, before * 0.7f, "the newer note keeps sounding");
            k.key (0x81, 57);                     // its own note-off ends it
            k.run (kSecond / 5);
            expectLessThan (k.rms (k.mark() - (size_t) kSecond / 10, k.mark()), before * 0.25f,
                            "then it ends (the organ's reverb rings on)");
            k.r.post (Command::Type::Overdub, 0, 0);
            k.step();
            k.run (kSecond * 2);
            // the overdub recorded it the same way: the pass after shows the note past the first note-off
            const auto clip = k.r.copyClip (0, 0);
            const auto offAt = (size_t) (kSecond / 10 + kSecond * 2 / 5) % (size_t) kSecond;
            expectGreaterThan (clipRms (clip, offAt + 2400, offAt + 12000), before * 0.5f);
        }

        beginTest ("all sound off (CC120) fades the voices out, it never cuts them");
        {
            auto organ = createInstrument (InstrumentPresets::indexOf ("organ-jazz"));
            organ->prepare (48000.0, 512);
            for (int m = 1; m < kInstrumentMacros; ++m)
                organ->setMacro (m, 0.0f);
            const auto midi = [&organ] (uint8_t a, uint8_t b, uint8_t c)
            {
                const uint8_t m[3] { a, b, c };
                organ->handleMidi (m, 3);
            };
            std::vector<float> out;
            const auto render = [&organ, &out] (int samples)
            {
                std::array<float, 256> l {}, r {};
                for (int done = 0; done < samples; done += 256)
                {
                    float* ch[] { l.data(), r.data() };
                    organ->process (ch, 2, 256);
                    out.insert (out.end(), l.begin(), l.end());
                }
            };
            for (const int note : { 45, 52, 57 })
                midi (0x90, (uint8_t) note, 110);
            render (9600);
            const auto rmsOf = [&out] (size_t from, size_t to)
            {
                double sum = 0.0;
                for (size_t i = from; i < to; ++i)
                    sum += (double) out[i] * out[i];
                return (float) std::sqrt (sum / (double) (to - from));
            };
            const auto steady = rmsOf (out.size() - 4800, out.size());
            const auto from = out.size();
            midi (0xb0, 120, 0);
            render (2560);
            expectGreaterThan (steady, 0.01f);
            // a cut is silent from the first sample; a fade still carries most of the level
            expectGreaterThan (rmsOf (from, from + 48), steady * 0.3f, "no cut at all sound off");
            expectEquals (organ->activeVoices(), 0);
            expectLessThan (rmsOf (out.size() - 512, out.size()), steady * 0.3f, "the voices are gone (the reverb rings on)");
        }

        // An instrument take closed late on a note that is held on: the overshoot (the note past
        // the loop end) is added to the loop start by the message thread only once the tail has
        // been recorded, which is after the loop's first wrap. Until then the loop start plays
        // the overshoot from where it was recorded, past the loop end, and when the folded buffer
        // is installed the loop plays on from it, the same samples. D3 is mid-cycle at this seam
        // (A2 crosses zero there and hides a cut).
        struct LateHeld { double rate; int64_t late; int outLatency; int block; int serviceEvery; };
        for (const auto& v : { LateHeld { 48000.0, 9600, 0, 64, 1 },     LateHeld { 48000.0, 9600, 0, 64, 16 },
                               LateHeld { 48000.0, 9600, 138, 64, 1 },   LateHeld { 48000.0, 9600, 138, 64, 16 },
                               LateHeld { 48000.0, 700, 138, 64, 16 },   LateHeld { 48000.0, 9600, 480, 256, 4 },
                               LateHeld { 48000.0, 20000, 64, 48, 23 },  LateHeld { 44100.0, 9000, 138, 64, 16 },
                               LateHeld { 96000.0, 19200, 276, 128, 8 }, LateHeld { 48000.0, 9600, 0, 64, 40 } })
        {
            beginTest ("a late close on a note held on past the first wrap: no jump at the seam while the fold waits for the tail; rate "
                       + juce::String (v.rate) + ", " + juce::String (v.late) + " late, output latency " + juce::String (v.outLatency)
                       + ", blocks of " + juce::String (v.block) + ", serviced every " + juce::String (v.serviceEvery));
            const auto second = (int64_t) v.rate;
            std::vector<float> heard[2];
            for (const int pass : { 0, 1 })   // 0: serviced after every block (the fold is installed as soon as it can be)
            {
                KeysRig k (v.rate);
                k.blockSize = v.block;
                k.r.autoService = false;
                k.serviceEvery = pass == 0 ? 1 : v.serviceEvery;
                k.r.post (Command::Type::SetDeviceLatency, 0, 0, 0, 0.0, v.outLatency);
                k.r.engine->setTrackInstrument (1, std::make_unique<SineKeys>());
                k.step (64);
                k.r.cycle (0, 0);                     // track 1 of 4 (no instrument) sets a 1 s scene loop
                k.step();
                k.run (second - 1);
                k.r.cycle (0, 0);
                k.step();
                k.r.post (Command::Type::Select, 1, 0);
                k.step();
                const auto boundary = k.r.anchor (0, 0) + 2 * second;
                while (k.r.pos() < boundary)
                    k.run (std::min<int64_t> (v.block, boundary - k.r.pos()));
                k.r.cycle (1, 0);
                k.step();
                k.run (second / 5);
                k.key (0x90, 50);
                k.run (second * 4 / 5 + v.late - 1);
                k.r.cycle (1, 0);                     // closed late, and the note is held on
                const auto closed = k.mark();
                k.step();
                expect (k.r.state (1, 0) == ClipState::Playing);
                expectEquals (k.r.length (1, 0), second);
                k.run (second * 2);                   // across two wraps: the tail is still being recorded at the first
                expectLessThan (k.maxStep (closed, k.mark()), kPop, "the ring past the loop end is heard at the seam before its fold is installed");
                k.key (0x80, 50);
                k.run (second * 2);
                expect (! k.r.slot (1, 0).wrapPending.load() && ! k.r.slot (1, 0).capturing.load(), "the fold was installed");
                expectLessThan (clipMaxStep (k.r.copyClip (1, 0)), kPop);
                expectLessThan (k.maxStep (closed, k.mark()), kPop);
                expectEquals (k.r.callbackAllocations, 0LL);
                heard[pass].assign (k.out.begin() + (std::ptrdiff_t) closed, k.out.end());
            }
            // whenever the fold is installed, the loop sounds the same: sample for sample
            expect (heard[0].size() == heard[1].size());
            int differing = 0;
            float worst = 0.0f;
            for (size_t i = 0; i < std::min (heard[0].size(), heard[1].size()); ++i)
                if (heard[0][i] != heard[1][i])
                {
                    ++differing;
                    worst = std::max (worst, std::abs (heard[0][i] - heard[1][i]));
                }
            expectEquals (differing, 0, "a later install changes what is heard, by up to " + juce::String (worst, 8));
        }

        // The end of what an instrument rings into the loop start fades out (endTail), back into
        // the overshoot when the tail after it is short. Every overshoot sample is under that
        // fade: the tail is decided when the last of them has arrived, not a chunk earlier.
        struct ShortTail { int outLatency; int64_t after; bool stop; const char* what; };
        for (const auto& v : { ShortTail { 138, 1000, false, "a new note 1000 samples after the close" },
                               ShortTail { 138, 150, false, "a new note 150 samples after the close" },
                               ShortTail { 138, 10, true, "the track stopped 10 samples after the close" },
                               ShortTail { 75, 300, true, "the track stopped 300 samples after the close" } })
        {
            beginTest (juce::String ("a late close on a held note whose tail is cut short: ") + v.what);
            KeysRig k;
            k.r.post (Command::Type::SetDeviceLatency, 0, 0, 0, 0.0, v.outLatency);
            k.r.engine->setTrackInstrument (1, std::make_unique<SineKeys>());
            k.step (64);
            k.r.cycle (0, 0);
            k.step();
            k.run (kSecond - 1);
            k.r.cycle (0, 0);
            k.step();
            k.r.post (Command::Type::Select, 1, 0);
            k.step();
            const auto boundary = k.r.anchor (0, 0) + 2 * kSecond;
            while (k.r.pos() < boundary)
                k.run (std::min<int64_t> (64, boundary - k.r.pos()));
            k.r.cycle (1, 0);
            k.step();
            k.run (kSecond / 5);
            k.key (0x90, 50);
            k.run (kSecond * 4 / 5 + kSecond / 5 - 1);
            k.r.cycle (1, 0);                     // closed 0.2 s late, the note held on
            const auto closed = k.mark();
            k.step();
            k.run (v.after);
            if (v.stop)
                k.r.post (Command::Type::StopTrack, 1);
            else
                k.key (0x90, 57);                 // a new note: the tail ends here
            k.run (kSecond / 2);
            if (v.stop)
            {
                k.r.post (Command::Type::LaunchScene, 0, 0);
                k.step();
            }
            k.run (kSecond * 2);
            k.key (0x80, 50);
            k.key (0x80, 57);
            k.run (kSecond * 2);
            expect (! k.r.slot (1, 0).wrapPending.load() && ! k.r.slot (1, 0).capturing.load(), "the fold was installed");
            expectLessThan (clipMaxStep (k.r.copyClip (1, 0)), kPop, "the overshoot ends on its fade, all of it");
            expectLessThan (k.maxStep (closed, k.mark()), kPop);
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        // A new note in the overshoot: the overshoot is no tail, it fades out under the take's own
        // fade-in where the take starts. One that ends inside that fade is recorded on until the
        // fade is over, so the loop keeps its level there.
        for (const int lat : { 0, 480 })
            for (const int past : { 1, 100, 239, 240, 1000 })   // samples the overshoot reaches into the take
            {
                beginTest ("a late close after a new note, the overshoot ending " + juce::String (past)
                           + " samples into the take's start; " + juce::String (lat) + " samples of output latency");
                constexpr int64_t kStart = 5000;
                KeysRig k;
                k.r.post (Command::Type::SetDeviceLatency, 0, 0, 0, 0.0, lat);
                auto keys = std::make_unique<SineKeys>();
                keys->steady = true;
                k.r.engine->setTrackInstrument (1, std::move (keys));
                k.step (64);
                k.r.cycle (0, 0);
                k.step();
                k.run (kSecond - 1);
                k.r.cycle (0, 0);
                k.step();
                k.r.post (Command::Type::Select, 1, 0);
                k.step();
                k.key (0x90, 50);                     // held from before the take
                const auto boundary = k.r.anchor (0, 0) + 2 * kSecond;
                while (k.r.pos() < boundary + kStart - 1)
                    k.run (std::min<int64_t> (64, boundary + kStart - 1 - k.r.pos()));
                k.r.cycle (1, 0);                     // pressed 5000 samples into the loop
                k.step();
                k.run (kSecond - kStart + 500 - 1);
                k.key (0x90, 57);                     // a new note 500 samples past the loop end,
                k.key (0x80, 50);                     // the old one let go: one level again 30 ms on
                k.run (kStart + past - 500);
                k.r.cycle (1, 0);                     // closed where the overshoot is `past` into the take
                k.step();
                expect (k.r.state (1, 0) == ClipState::Playing);
                expectEquals (k.r.length (1, 0), kSecond);
                k.run (kSecond * 3);
                expect (! k.r.slot (1, 0).wrapPending.load() && ! k.r.slot (1, 0).capturing.load(), "the fold was installed");
                const auto clip = k.r.copyClip (1, 0);
                float lowest = 1.0f, highest = 0.0f;
                for (auto i = kStart - 1500; i < kStart + 1500; ++i)
                {
                    lowest = std::min (lowest, clip[(size_t) i]);
                    highest = std::max (highest, clip[(size_t) i]);
                }
                const auto level = clip[(size_t) kStart + 5000];   // (the held note, well inside the take)
                expectGreaterThan (level, 0.1f);
                expectGreaterThan (lowest, level * 0.97f, "no dip where the overshoot ends and the take starts");
                expectLessThan (highest, level * 1.03f, "no bump there");
                expectLessThan (clipMaxStep (clip), kPop);
                expectEquals (k.r.callbackAllocations, 0LL);
            }

        // The same when the loop wraps before the engine can know whether a new note was struck in
        // the overshoot (its last samples arrive the record latency after the close).
        for (const int before : { 100, 479, 480, 481, 1 })
        {
            beginTest ("a late close on a held note " + juce::String (before) + " samples before the loop end, 480 samples of output latency");
            KeysRig k;
            k.r.autoService = false;
            k.serviceEvery = 16;
            k.r.post (Command::Type::SetDeviceLatency, 0, 0, 0, 0.0, 480);
            k.r.engine->setTrackInstrument (1, std::make_unique<SineKeys>());
            k.step (64);
            k.r.cycle (0, 0);
            k.step();
            k.run (kSecond - 1);
            k.r.cycle (0, 0);
            k.step();
            k.r.post (Command::Type::Select, 1, 0);
            k.step();
            const auto boundary = k.r.anchor (0, 0) + 2 * kSecond;
            while (k.r.pos() < boundary)
                k.run (std::min<int64_t> (64, boundary - k.r.pos()));
            k.run (kSecond * 8 / 10 - 1);
            k.r.cycle (1, 0);                     // pressed 0.8 s into the loop
            k.step();
            k.run (kSecond / 20);
            k.key (0x90, 50);
            k.run (kSecond * 2 - kSecond * 8 / 10 - kSecond / 20 - before - 1);
            k.r.cycle (1, 0);                     // closed just before the end of the next loop, the note held on
            const auto closed = k.mark();
            k.step();
            expect (k.r.state (1, 0) == ClipState::Playing);
            expectEquals (k.r.length (1, 0), kSecond);
            k.run (kSecond * 2);
            k.key (0x80, 50);
            k.run (kSecond * 2);
            expect (! k.r.slot (1, 0).wrapPending.load() && ! k.r.slot (1, 0).capturing.load(), "the fold was installed");
            expectLessThan (clipMaxStep (k.r.copyClip (1, 0)), kPop);
            expectLessThan (k.maxStep (closed, k.mark()), kPop, "no jump at the wrap, the decision or the install");
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        for (const int lat : { 0, 480 })
        {
            beginTest ("Tempo mode: an instrument's take closed late on a held note; " + juce::String (lat) + " samples of output latency");
            KeysRig k;
            k.r.post (Command::Type::SetDeviceLatency, 0, 0, 0, 0.0, lat);
            k.r.engine->setTrackInstrument (0, std::make_unique<SineKeys>());
            k.r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
            k.r.post (Command::Type::SetTempo, 0, 0, 0, 133.0);
            k.r.post (Command::Type::TransportPlay);
            k.step (64);
            const auto bar = (int64_t) (48000.0 * 60.0 / 133.0 * 4.0);
            const auto at = k.mark();
            k.r.cycle (0, 0);
            k.step();
            k.run (kSecond / 20);
            k.key (0x90, 50);
            k.run (bar + bar * 3 / 10);           // 1.3 bars in: the take is one bar, closed late
            k.r.cycle (0, 0);
            k.step();
            expect (k.r.state (0, 0) == ClipState::Playing);
            k.run (bar * 2);
            k.key (0x80, 50);
            k.run (bar * 2);
            expectLessThan (clipMaxStep (k.r.copyClip (0, 0)), kPop);
            expectLessThan (k.maxStep (at, k.mark()), kPop, "heard");
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        // A take started inside the scene's loop and closed late by Stop Track, a note held: what
        // it recorded past the loop end is added to the loop start and ends there on a fade.
        for (const int lat : { 0, 138, 480 })
        {
            beginTest ("an instrument's take closed late by Stop Track on a held note: its overshoot ends on a fade; latency " + juce::String (lat));
            KeysRig k;
            k.r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
            k.r.engine->setTrackInstrument (0, std::make_unique<SineKeys>());
            k.step (64);
            k.r.cycle (1, 0);                     // the scene's loop: 12000 samples (silent)
            k.step();
            k.run (11999);
            k.r.cycle (1, 0);
            k.step();
            k.run (12000 + 4500);
            k.key (0x90, 50);
            k.r.cycle (0, 0);                     // the take starts 4500 samples into the loop
            k.step();
            k.run (12000 + 1000);                 // ... and is stopped 5500 samples into the next round
            k.r.post (Command::Type::StopTrack, 0);
            k.step();
            k.run (kSecond / 2);
            expect (k.r.state (0, 0) == ClipState::Stopped, "stopped");
            expectEquals (k.r.length (0, 0), (int64_t) 12000);
            const auto at = k.mark();
            k.r.cycle (0, 0);
            k.run (kSecond);
            k.key (0x80, 50);
            k.run (kSecond);
            expect (! k.r.slot (0, 0).wrapPending.load(), "folded");
            expectLessThan (clipMaxStep (k.r.copyClip (0, 0)), kPop, "the loop has no jump where the overshoot ends");
            expectLessThan (k.maxStep (at, k.mark()), kPop, "heard");
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        // An overdub started while the take's overshoot is still to be folded into the loop (the
        // take closed late, its tail still recorded), then stopped on a held note: the layer ends
        // on a fade like any other.
        for (const int lat : { 0, 111 })
            for (const int gap : { 400, 3900 })
                for (const bool scene : { false, true })
                {
                    beginTest ("an instrument's overdub started " + juce::String (gap) + " samples after a take closed late, stopped by "
                               + juce::String (scene ? "another scene" : "Stop Track") + " on a held note; latency " + juce::String (lat));
                    KeysRig k;
                    k.r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
                    k.r.engine->setSceneSwitch (SceneSwitch::Immediate);
                    auto keys = std::make_unique<SineKeys>();
                    keys->steady = true;
                    k.r.engine->setTrackInstrument (0, std::move (keys));
                    k.step (64);
                    k.r.cycle (1, 0);                     // the scene's loop: 12000 samples (silent)
                    k.step();
                    k.run (11999);
                    k.r.cycle (1, 0);
                    k.step();
                    k.run (12000 + 4500);
                    k.key (0x90, 50);
                    k.r.cycle (0, 0);                     // the take starts 4500 samples into the loop
                    k.step();
                    k.run (12000 + 1000);                 // ... and is closed 1000 samples late
                    k.r.cycle (0, 0);
                    k.step();
                    k.run (gap);
                    k.r.post (Command::Type::Overdub, 0, 0);
                    k.step();
                    expect (k.r.state (0, 0) == ClipState::Overdubbing, "overdubbing");
                    k.run (5000);
                    if (scene)
                        k.r.cycle (1, 1);                 // (a take in the other scene stops this one)
                    else
                        k.r.post (Command::Type::StopTrack, 0);
                    k.step();
                    k.run (kSecond / 2);
                    k.key (0x80, 50);
                    if (scene)
                        k.r.post (Command::Type::StopAll);
                    k.run (kSecond);
                    expect (k.r.state (0, 0) == ClipState::Stopped, "stopped");
                    expect (! k.r.slot (0, 0).wrapPending.load(), "folded");
                    expectLessThan (clipMaxStep (k.r.copyClip (0, 0)), kPop, "the layer has no cut end");
                    expectEquals (k.r.callbackAllocations, 0LL);
                }

        // A take ended by another scene and its scene launched again at once: the loop waits for
        // the take's end to arrive, then starts on a fade like any other.
        for (const int lat : { 0, 128, 480 })
            for (const int after : { 30, 103, 300 })
            {
                beginTest ("an instrument's take ended by another scene, its scene launched " + juce::String (after)
                           + " samples later; latency " + juce::String (lat));
                KeysRig k;
                k.r.post (Command::Type::SetDeviceLatency, 0, 0, 0, 0.0, lat);
                k.r.engine->setSceneSwitch (SceneSwitch::Immediate);
                auto keys = std::make_unique<SineKeys>();
                keys->steady = true;
                k.r.engine->setTrackInstrument (0, std::move (keys));
                k.step (64);
                k.r.cycle (1, 1);                     // scene 2: a loop of 9000 samples (silent)
                k.step();
                k.run (8999);
                k.r.cycle (1, 1);
                k.step();
                k.run (3000);
                k.r.cycle (1, 0);                     // scene 1: a loop of 12000 samples
                k.step();
                k.run (11999);
                k.r.cycle (1, 0);
                k.step();
                k.run (12000 + 3000);
                k.key (0x90, 50);
                k.r.cycle (0, 0);                     // the take, 3000 samples into the loop
                k.step();
                k.run (14000);
                const auto at = k.mark();
                k.r.cycle (1, 1);                     // scene 2 takes over: the take ends here
                k.step();
                k.run (after - 1);
                k.r.post (Command::Type::LaunchScene, 0, 0);
                k.step();
                k.run (kSecond);
                expect (k.r.state (0, 0) == ClipState::Playing, "playing");
                k.key (0x80, 50);
                k.run (kSecond);
                expectLessThan (clipMaxStep (k.r.copyClip (0, 0)), kPop, "the loop has no jump");
                expectLessThan (k.maxStep (at, k.mark()), kPop, "heard");
                expectEquals (k.r.callbackAllocations, 0LL);
            }

        // An overdub ended and started again just as its last sample has arrived (at once without
        // latency), a note held: the layer goes on, its end is not cut.
        for (const int lat : { 0, 138 })
        {
            beginTest ("an instrument's overdub ended and started again as its last sample arrives; latency " + juce::String (lat));
            KeysRig k;
            k.r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
            auto keys = std::make_unique<SineKeys>();
            keys->steady = true;
            k.r.engine->setTrackInstrument (0, std::move (keys));
            k.step (64);
            k.r.cycle (0, 0);
            k.step();
            k.run (kSecond - 1);
            k.r.cycle (0, 0);                     // a silent one second loop
            k.step();
            k.run (300);
            k.key (0x90, 45);
            k.run (kSecond / 10);
            const auto at = k.mark();
            k.r.post (Command::Type::Overdub, 0, 0);
            k.step();
            k.run (kSecond / 5);
            k.r.post (Command::Type::Overdub, 0, 0);
            if (lat > 0)
                k.step (lat - lat / 2);           // (an instrument's record latency: the output's)
            k.r.post (Command::Type::Overdub, 0, 0);
            k.step();
            expect (k.r.state (0, 0) == ClipState::Overdubbing, "overdubbing again");
            k.run (kSecond / 5);
            k.r.post (Command::Type::Overdub, 0, 0);
            k.step();
            k.run (kSecond / 5);
            k.key (0x80, 45);
            k.run (kSecond * 2);
            expectLessThan (clipMaxStep (k.r.copyClip (0, 0)), kPop, "the layer has no cut");
            expectLessThan (k.maxStep (at, k.mark()), kPop, "heard");
        }

        // An overdub ended, started again while its tail is recorded and stopped inside the new
        // layer's fade-in, a note held: the tail goes on fading out under the new layer, to its end.
        for (const int lat : { 0, 37, 138 })
            for (const int again : { 88, 400 })
                for (const int stop : { 20, 49, 150 })
                {
                    beginTest ("an instrument's overdub started again " + juce::String (again) + " samples after its end and stopped "
                               + juce::String (stop) + " samples later; latency " + juce::String (lat));
                    KeysRig k;
                    k.r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
                    auto keys = std::make_unique<SineKeys>();
                    keys->steady = true;
                    k.r.engine->setTrackInstrument (0, std::move (keys));
                    k.step (64);
                    k.r.cycle (0, 0);
                    k.step();
                    k.run (kSecond - 1);
                    k.r.cycle (0, 0);                     // a silent one second loop
                    k.step();
                    k.run (300);
                    k.key (0x90, 45);
                    k.run (kSecond / 10);
                    k.r.post (Command::Type::Overdub, 0, 0);
                    k.step();
                    k.run (kSecond / 5);
                    k.r.post (Command::Type::Overdub, 0, 0);
                    k.step();
                    k.run (again - 1);
                    k.r.post (Command::Type::Overdub, 0, 0);
                    k.step();
                    expect (k.r.state (0, 0) == ClipState::Overdubbing, "overdubbing again");
                    k.run (stop - 1);
                    k.r.post (Command::Type::StopTrack, 0);
                    k.step();
                    k.run (kSecond / 5);
                    k.key (0x80, 45);
                    k.run (kSecond * 2);
                    expect (k.r.state (0, 0) == ClipState::Stopped, "stopped");
                    expectLessThan (clipMaxStep (k.r.copyClip (0, 0)), kPop, "neither layer has a cut");
                    expectEquals (k.r.callbackAllocations, 0LL);
                }

        // The buffer runs full under a held note: the take closes itself, in whole lengths of the
        // scene (or bars) where there are any, and the note runs over its end without a jump.
        for (const int lat : { 0, 480 })
            for (const int kind : { 0, 1, 2 })
            {
                static const char* const names[] { "the first loop", "beside a shorter loop", "Tempo mode" };
                beginTest ("an instrument's take that ends because its buffer is full, a note held: " + juce::String (names[kind])
                           + "; " + juce::String (lat) + " samples of output latency");
                KeysRig k (48000.0, 2.5);
                k.r.post (Command::Type::SetDeviceLatency, 0, 0, 0, 0.0, lat);
                k.r.engine->setTrackInstrument (1, std::make_unique<SineKeys>());
                k.step (64);
                if (kind == 1)
                {
                    k.r.cycle (0, 0);
                    k.step();
                    k.run (kSecond - 1);
                    k.r.cycle (0, 0);
                    k.step();
                }
                else if (kind == 2)
                {
                    k.r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
                    k.r.post (Command::Type::SetTempo, 0, 0, 0, 133.0);
                    k.r.post (Command::Type::TransportPlay);
                }
                k.r.post (Command::Type::Select, 1, 0);
                k.step();
                k.run (kSecond * 3 / 10);
                const auto at = k.mark();
                k.r.cycle (1, 0);
                k.step();
                k.run (kSecond / 20);
                k.key (0x90, 50);
                k.run (kSecond * 6);              // the buffer is full after 2.5 s
                expect (k.r.state (1, 0) == ClipState::Playing, "closed");
                k.key (0x80, 50);
                k.run (kSecond * 3);
                expect (! k.r.slot (1, 0).wrapPending.load() && ! k.r.slot (1, 0).capturing.load(), "settled");
                expectLessThan (clipMaxStep (k.r.copyClip (1, 0)), kPop);
                expectLessThan (k.maxStep (at, k.mark()), kPop, "heard");
                expectEquals (k.r.callbackAllocations, 0LL);
            }

        beginTest ("a take or an overdub that ends with no tail (a stop, an overdub at once, a new note) still ends on a fade");
        {
            // Stop All while the take records a held note
            {
                KeysRig k;
                k.r.engine->setTrackInstrument (0, std::make_unique<SineKeys>());
                k.step (64);
                k.key (0x90, 45);
                k.run (kSecond / 10);
                k.r.cycle (0, 0);
                k.step();
                k.run (kSecond * 73 / 100);
                k.r.post (Command::Type::StopAll);
                k.step();
                k.run (kSecond / 2);
                expectLessThan (clipMaxStep (k.r.copyClip (0, 0)), kPop, "stopped while recording: the clip's end runs into its start");
                const auto at = k.mark();
                k.r.post (Command::Type::LaunchScene, 0, 0);
                k.step();
                k.run (kSecond * 2);
                expectLessThan (k.maxStep (at, k.mark()), kPop, "and it loops without a jump");
            }
            // the press that closes the take starts an overdub (press mode OVERDUB), the note held on
            {
                KeysRig k;
                k.r.engine->setTrackInstrument (0, std::make_unique<SineKeys>());
                k.step (64);
                k.key (0x90, 45);
                k.run (kSecond / 10);
                k.r.cycle (0, 0);
                const auto at = k.mark();
                k.step();
                k.run (kSecond * 73 / 100);
                k.r.cycle (0, 0);                 // Recording -> Playing
                k.r.post (Command::Type::Overdub, 0, 0);   // -> Overdubbing in the same block
                k.step();
                expect (k.r.state (0, 0) == ClipState::Overdubbing);
                k.run (kSecond / 3);
                k.r.post (Command::Type::Overdub, 0, 0);
                k.step();
                k.run (kSecond * 3);
                k.key (0x80, 45);
                k.run (kSecond);
                expectLessThan (k.maxStep (at, k.mark()), kPop, "take, overdub at once, its end: no jump on any pass");
                expectLessThan (clipMaxStep (k.r.copyClip (0, 0)), kPop);
            }
            // a new note struck right at the loop end: no tail, the end fades over the seam
            {
                KeysRig k;
                k.r.engine->setTrackInstrument (0, std::make_unique<SineKeys>());
                k.step (64);
                k.key (0x90, 45);
                k.run (kSecond / 10);
                k.r.cycle (0, 0);
                k.step();
                k.run (kSecond * 73 / 100);
                k.r.cycle (0, 0);
                k.key (0x90, 52);                 // struck with the close
                const auto at = k.mark();
                k.step();
                k.run (kSecond * 2);
                k.key (0x80, 45);
                k.key (0x80, 52);
                k.run (kSecond);
                expectLessThan (clipMaxStep (k.r.copyClip (0, 0)), kPop, "a new note at the close: the clip still has no hard end");
                expectLessThan (k.maxStep (at, k.mark()), kPop);
            }
        }

        // An overdub ended inside its own fade-in, a note held: the tail that records on goes on
        // rising from the gain the overdub had reached, it does not jump to full.
        // The same while the take's own tail still records: that tail fades out to its end.
        for (const int lat : { 0, 138 })
            for (const bool ringing : { false, true })
            for (const int length : { 10, 25, 100, 239 })
            {
                beginTest ("an instrument's overdub of " + juce::String (length) + " samples, a note held"
                           + (ringing ? " since the take" : "") + ": no jump where it ends; latency " + juce::String (lat));
                KeysRig k;
                k.r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
                auto keys = std::make_unique<SineKeys>();
                keys->steady = true;
                k.r.engine->setTrackInstrument (0, std::move (keys));
                k.step (64);
                k.r.cycle (0, 0);
                k.step();
                k.run (kSecond / 2);
                if (ringing)
                    k.key (0x90, 45);
                k.run (kSecond / 2 - 1);
                k.r.cycle (0, 0);                     // a one second loop
                k.step();
                k.run (300);
                if (! ringing)
                    k.key (0x90, 45);
                k.run (kSecond / 10);
                const auto at = k.mark();
                k.r.post (Command::Type::Overdub, 0, 0);
                k.step();
                k.run (length - 1);
                k.r.post (Command::Type::Overdub, 0, 0);
                k.step();
                k.run (kSecond / 5);
                k.key (0x80, 45);
                k.run (kSecond * 2);
                expectEquals (k.r.slot (0, 0).layerCount.load(), 2);
                const auto clip = k.r.copyClip (0, 0);
                expectLessThan (clipMaxStep (clip), kPop, "the layer rises without a jump");
                expectGreaterThan (clipRms (clip, 0, clip.size()), 0.01f, "the note is in the loop");
                expectLessThan (k.maxStep (at, k.mark()), kPop, "heard");
            }

        beginTest ("an overdub started while the last overdub's tail is recorded: a layer of its own, and undo leaves no cut");
        {
            KeysRig k;
            k.r.post (Command::Type::SetDeviceLatency, 0, 0, 96, 64.0, 128);   // in 96, out 128, MIDI buffer 64
            k.r.engine->setTrackInstrument (0, std::make_unique<SineKeys>());
            k.step (64);
            k.r.cycle (0, 0);
            k.step();
            k.run (kSecond - 1);
            k.r.cycle (0, 0);                     // a silent one second loop
            k.step();
            k.run (kSecond / 10);
            k.r.post (Command::Type::Overdub, 0, 0);
            k.step();
            k.key (0x90, 45);
            k.run (kSecond / 5);
            k.r.post (Command::Type::Overdub, 0, 0);   // overdub 1 ends on the held note: its tail records on
            k.step();
            k.run (kSecond / 10);
            expectEquals (k.r.slot (0, 0).layerCount.load(), 2);
            k.r.post (Command::Type::Overdub, 0, 0);   // overdub 2 starts during that tail
            k.step();
            k.run (kSecond / 5);
            expectEquals (k.r.slot (0, 0).layerCount.load(), 3, "the second overdub is a layer of its own");
            k.r.post (Command::Type::Overdub, 0, 0);
            k.step();
            k.key (0x80, 45);
            k.run (kSecond * 2);
            expectLessThan (clipMaxStep (k.r.copyClip (0, 0)), kPop, "tail into overdub: one unbroken note in the clip");
            const auto at = k.mark();
            k.r.post (Command::Type::Undo, 0, 0);
            k.step();
            k.run (kSecond * 2);
            expectEquals (k.r.slot (0, 0).layerCount.load(), 2);
            const auto clip = k.r.copyClip (0, 0);
            expectLessThan (clipMaxStep (clip), kPop, "undo takes the second overdub out and leaves the first one's tail faded, not cut");
            expectGreaterThan (clipRms (clip, 0, clip.size()), 0.01f, "the first overdub is still there");
            expectLessThan (k.maxStep (at, k.mark()), kPop);
        }

        beginTest ("a tail that has ended does not keep the loop busy after the transport restarts");
        {
            KeysRig k;
            k.r.engine->setTrackInstrument (0, std::make_unique<SineKeys>());
            k.step (64);
            k.run (kSecond * 3);                  // the transport is far along when the take ends
            k.r.cycle (0, 0);
            k.step();
            k.key (0x90, 45);
            k.run (kSecond - 1);
            k.r.cycle (0, 0);                     // closed on the held note: the tail starts
            k.step();
            k.run (kSecond / 4);
            const auto closedVersion = k.r.slot (0, 0).contentVersion.load();
            k.key (0x80, 45);
            k.run (kSecond);                      // the tail has ended (silence)
            expect (! k.r.slot (0, 0).capturing.load());
            expect (k.r.slot (0, 0).contentVersion.load() != closedVersion,
                    "what the tail wrote after the close counts as changed content (a save made meanwhile is stale)");
            k.r.post (Command::Type::StopAll);
            k.step();
            k.run (kSecond / 4);
            k.r.post (Command::Type::LaunchScene, 0, 0);   // the timeline starts again at 0
            k.step();
            k.run (256);
            expect (! k.r.slot (0, 0).capturing.load(), "the old timeline's tail window is closed");
            k.r.post (Command::Type::Overdub, 0, 0);
            k.step();
            k.run (kSecond / 4);
            k.r.post (Command::Type::Overdub, 0, 0);
            k.step();
            k.run (kSecond / 2);
            k.r.post (Command::Type::Undo, 0, 0);
            k.step();
            k.run (kSecond / 4);
            expectEquals (k.r.slot (0, 0).layerCount.load(), 1, "undo is not held up");
        }
    }
};

static PianoLoopClicksTest pianoLoopClicksTest;
