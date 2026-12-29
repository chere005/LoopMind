// MIDI editing (docs/DESIGN.md "MIDI editing"): instrument takes keep their MIDI on Loops cells and
// Multitrack items; the editor's edits, its undo, the render that replaces the take's audio, the
// project file (old projects without MIDI still open) and the engine's capture.

#include "TestRig.h"
#include "instruments/Instrument.h"
#include "model/MidiClip.h"
#include "model/MidiEditSession.h"
#include "model/LoopStack.h"
#include "model/MidiTakes.h"
#include "model/Project.h"
#include "model/ProjectState.h"
#include "model/SongModel.h"

#include <juce_core/juce_core.h>
#include <atomic>
#include <chrono>
#include <cmath>

namespace
{
using namespace lmtest;
const juce::String kCategory = "MidiEdit";
constexpr int64_t kSecond = 48000;

int presetIndex (const char* id) { return InstrumentPresets::indexOf (id); }

MidiClip loopOf (int64_t length, const char* instrument = "ep-tine")
{
    MidiClip c;
    c.length = length;
    c.cyclic = true;
    c.instrument = instrument;
    c.macros = InstrumentPresets::get (std::max (0, presetIndex (instrument))).macroDefaults;
    return c;
}

float rms (const std::vector<float>& x, int64_t from, int64_t to)
{
    double sum = 0.0;
    from = std::max<int64_t> (0, from);
    to = std::min<int64_t> ((int64_t) x.size(), to);
    for (auto i = from; i < to; ++i)
        sum += (double) x[(size_t) i] * x[(size_t) i];
    return to > from ? (float) std::sqrt (sum / (double) (to - from)) : 0.0f;
}

/** The first sample from `from` on louder than `threshold` (a loop's start may hold the ring-out of its end). */
int64_t onset (const std::vector<float>& x, int64_t from = 0, float threshold = 1.0e-4f)
{
    for (auto i = (size_t) std::max<int64_t> (0, from); i < x.size(); ++i)
        if (std::abs (x[i]) > threshold)
            return (int64_t) i;
    return -1;
}

juce::File tempProject (const juce::String& name)
{
    auto f = juce::File::getSpecialLocation (juce::File::tempDirectory)
                 .getChildFile ("LoopMindMidiEdit-" + name + "-" + juce::String (juce::Random::getSystemRandom().nextInt()));
    f.deleteRecursively();
    return f;
}

/** A level while a key is down, gone 2 ms after its release: its sound starts on the sample the note
    reaches it and leaves nothing to ring on into the loop start. */
class Blip final : public Instrument
{
public:
    Blip() : Instrument (InstrumentPresets::indexOf ("organ-jazz")) {}
    void prepare (double, int) override {}
    int activeVoices() const noexcept override { return held; }
    void panic() noexcept override { held = 0; level = 0.0f; }
protected:
    void noteOn (int, float) noexcept override { ++held; }
    void noteOff (int) noexcept override { held = std::max (0, held - 1); }
    void sustainChanged (bool) noexcept override {}
    void renderBlock (float* left, float* right, int n) noexcept override
    {
        for (int i = 0; i < n; ++i)
        {
            level = held > 0 ? 0.2f : std::max (0.0f, level - 0.002f);
            left[i] = right[i] = level;
        }
    }
private:
    int held = 0;
    float level = 0.0f;
};

/** An instrument track (track 0, the Tine EP or a Blip) and the model, ticked like the app's UI timer. */
struct KeysRig
{
    explicit KeysRig (int outputLatency = 0, bool blip = false, double rate = 48000.0) : r (rate, 20.0, 0, 4, false, true, 0.0f, 0.0f)
    {
        r.source = [] (int64_t, int) { return 0.0f; };
        for (int t = 0; t < kMaxTracks; ++t)
            r.engine->trackParams (t).monitor.store (false);
        r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
        r.post (Command::Type::SetCountIn, 0, 0, 0);
        r.post (Command::Type::SetMetronome, 0, 0, 0);
        r.post (Command::Type::SetDeviceLatency, 0, 0, 0, 0.0, outputLatency);
        r.post (Command::Type::Select, 0, 0);
        if (blip)
            r.engine->setTrackInstrument (0, std::make_unique<Blip>());
        else
            r.engine->setTrackInstrument (0, createInstrument (presetIndex ("ep-tine")));
        r.block (64);
    }
    Engine& e() { return *r.engine; }
    void key (uint8_t status, int note, int velocity = 100)
    {
        const uint8_t m[3] { status, (uint8_t) note, (uint8_t) velocity };
        r.engine->pushKeyboardMidi (7, m, 3);
    }
    void run (int64_t samples)
    {
        for (int64_t done = 0; done < samples;)
        {
            const auto n = (int) std::min<int64_t> (64, samples - done);
            r.block (n);
            done += n;
        }
    }
    void settle (int64_t samples = 960)
    {
        run (samples);
        MidiTakes::service (e(), info);
    }
    /** A one second take on (0, scene): a note from `on` to `off` samples into it. Returns the
        transport positions the note-on / note-off reached the instrument at. */
    std::pair<int64_t, int64_t> recordTake (int scene, int64_t on, int64_t off, int note = 60, int velocity = 90)
    {
        r.cycle (0, scene);
        r.block (1);
        const auto start = r.pos();
        run (on - (r.pos() - start));
        const auto onAt = r.pos();
        key (0x90, note, velocity);
        run (off - on);
        const auto offAt = r.pos();
        key (0x80, note, 0);
        run (kSecond - (r.pos() - start));
        r.cycle (0, scene);
        r.block (1);
        settle (2 * kSecond);   // the ring-out recorded on into the loop start (Engine::kTailMaxSeconds, at most the loop)
        return { onAt, offAt };
    }
    /** An overdub on (0, 0): `note` from `at` samples into it for `held` samples, then `after` more. */
    void overdub (int note, int64_t at, int64_t held = 4800, int64_t after = kSecond)
    {
        r.post (Command::Type::Overdub, 0, 0);
        r.block (1);
        run (at);
        key (0x90, note, 70);
        run (held);
        key (0x80, note, 0);
        run (after);
        r.post (Command::Type::Overdub, 0, 0);
        r.block (1);
        settle (2 * kSecond);
    }
    /** The device restarts at `rate` and the session's loops are converted from `from`. */
    bool convertTo (double rate, double from, juce::String& error)
    {
        e().audioStopped();
        e().prepare (rate, 4096, r.numIn, r.numOut);
        r.post (Command::Type::StopAll);
        e().process (nullptr, 0, nullptr, 0, 0, nullptr);
        run (2048);
        const auto ok = ProjectIO::resampleSession (e(), from, error);
        settle (2048);
        settle();
        return ok;
    }
    Rig r;
    ProjectInfo info;
};

const MidiControl* findControl (const MidiClip& c, uint8_t status, uint8_t data1)
{
    for (const auto& k : c.controls)
        if (k.data[0] == status && k.data[1] == data1)
            return &k;
    return nullptr;
}
} // namespace

//==============================================================================
class MidiEditModelTest : public juce::UnitTest
{
public:
    MidiEditModelTest() : juce::UnitTest ("MidiEditModel", kCategory) {}

    void runTest() override
    {
        beginTest ("move, resize, delete, add and velocity on a loop: starts wrap at the loop end");
        {
            auto c = loopOf (48000);
            const auto a = MidiEdit::addNote (c, 1000, 4800, 60, 100);
            const auto b = MidiEdit::addNote (c, 47000, 4800, 64, 80);
            expectEquals ((int) c.notes.size(), 2);
            expect (c.notes.front().id == a, "notes stay in time order");
            expect (MidiEdit::move (c, { a }, 47500, 2));
            expectEquals (c.find (a)->start, (int64_t) 500);
            expectEquals ((int) c.find (a)->pitch, 62);
            expect (MidiEdit::move (c, { a, b }, 0, 100), "the group's pitch shift stops at 127");
            expectEquals ((int) c.find (b)->pitch, 127);
            expectEquals ((int) c.find (a)->pitch, 125);
            expect (MidiEdit::resize (c, { a }, -100000));
            expectEquals (c.find (a)->length, MidiEdit::kMinLength);
            expect (MidiEdit::setLength (c, { a }, 1000000));
            expectEquals (c.find (a)->length, (int64_t) 48000, "at most one loop long");
            expect (MidiEdit::setVelocity (c, { a, b }, 300));
            expectEquals ((int) c.find (a)->velocity, 127);
            expect (MidiEdit::changeVelocity (c, { b }, -500));
            expectEquals ((int) c.find (b)->velocity, 1);
            expect (! MidiEdit::changeVelocity (c, { b }, -1), "nothing changed");
            expect (MidiEdit::remove (c, { a }));
            expectEquals ((int) c.notes.size(), 1);
            expect (c.find (a) == nullptr);
            expect (! MidiEdit::remove (c, { a }));
        }

        beginTest ("a Multitrack take clamps instead of wrapping, and a group keeps its shape");
        {
            MidiClip c;
            c.length = 10000;
            const auto a = MidiEdit::addNote (c, 100, 500, 60, 100);
            const auto b = MidiEdit::addNote (c, 9000, 500, 62, 100);
            expect (MidiEdit::move (c, { a, b }, 5000, 0));
            expectEquals (c.find (b)->start, (int64_t) 9999);
            expectEquals (c.find (a)->start, (int64_t) 1099, "both moved by the same amount");
            expect (MidiEdit::move (c, { a, b }, -100000, 0));
            expectEquals (c.find (a)->start, (int64_t) 0);
            expectEquals (c.find (b)->start, (int64_t) 8900);
        }

        beginTest ("quantize: starts to the nearest step, lengths to whole steps");
        {
            auto c = loopOf (48000);
            const auto a = MidiEdit::addNote (c, 1600, 4800, 60, 100);
            const auto b = MidiEdit::addNote (c, 47000, 1000, 62, 100);
            MidiGrid grid;
            grid.beat = 12000.0;
            grid.division = 4;   // 3000-sample steps
            expect (MidiEdit::quantize (c, { a, b }, grid, false));
            expectEquals (c.find (a)->start, (int64_t) 3000);
            expectEquals (c.find (b)->start, (int64_t) 0, "a start rounded onto the loop end is the loop start");
            expectEquals (c.find (a)->length, (int64_t) 4800, "lengths kept");
            expect (MidiEdit::quantize (c, { a, b }, grid, true));
            expectEquals (c.find (a)->length, (int64_t) 6000);
            expectEquals (c.find (b)->length, (int64_t) 3000, "at least one step");
            grid.origin = 1000.0;
            expect (MidiEdit::quantize (c, { a }, grid, false));
            expectEquals (c.find (a)->start, (int64_t) 4000, "the grid's origin");
        }

        beginTest ("undo and redo restore every edit in order");
        {
            auto c = loopOf (48000);
            MidiHistory h;
            h.push (c);
            const auto a = MidiEdit::addNote (c, 0, 1000, 60, 100);
            h.push (c);
            MidiEdit::move (c, { a }, 500, 0);
            h.push (c);
            MidiEdit::setVelocity (c, { a }, 20);
            expect (h.undo (c));
            expectEquals ((int) c.find (a)->velocity, 100);
            expectEquals (c.find (a)->start, (int64_t) 500);
            expect (h.undo (c));
            expectEquals (c.find (a)->start, (int64_t) 0);
            expect (h.undo (c));
            expect (c.notes.empty());
            expect (! h.undo (c));
            expect (h.redo (c) && h.redo (c) && h.redo (c));
            expectEquals ((int) c.find (a)->velocity, 20);
            expect (! h.redo (c));
            expect (h.undo (c));
            h.push (c);
            MidiEdit::remove (c, { a });
            expect (! h.canRedo(), "a new edit drops what was undone");
        }

        beginTest ("the project's JSON keeps notes, controls, instrument and trim");
        {
            auto c = loopOf (96000, "organ-jazz");
            c.exactLength = 96000.5;
            c.trim = 0.5f;
            c.macros[2] = 0.75f;
            c.instrumentName = "Jazz Organ";
            MidiEdit::addNote (c, 10, 2000, 48, 33);
            MidiEdit::addNote (c, 95000, 4000, 72, 127);
            c.controls.push_back ({ 5, { 0xb0, 64, 127 }, 3, 1 });
            c.controls.push_back ({ 900, { 0xe0, 0, 80 }, 3, 1 });
            const auto text = juce::JSON::toString (MidiJson::toVar (c));
            const auto back = MidiJson::fromVar (juce::JSON::parse (text));
            expect (back != nullptr);
            if (back == nullptr) return;
            expectEquals (back->instrument, juce::String ("organ-jazz"));
            expectEquals (back->instrumentName, juce::String ("Jazz Organ"));
            expect (back->cyclic);
            expectEquals (back->length, (int64_t) 96000);
            expectWithinAbsoluteError (back->exactLength, 96000.5, 1e-9);
            expectWithinAbsoluteError (back->trim, 0.5f, 1e-6f);
            expectWithinAbsoluteError (back->macros[2], 0.75f, 1e-6f);
            expectEquals ((int) back->notes.size(), 2);
            expectEquals (back->notes[1].start, (int64_t) 95000);
            expectEquals (back->notes[1].length, (int64_t) 4000);
            expectEquals ((int) back->notes[0].velocity, 33);
            expectEquals ((int) back->controls.size(), 2);
            expectEquals ((int) back->controls[1].data[2], 80);
            expect (MidiJson::fromVar ({}) == nullptr, "no \"midi\": an audio take");
            expect (MidiJson::fromVar (juce::JSON::parse ("{\"name\":\"x\"}")) == nullptr);
        }

        beginTest ("the recorder pairs note-offs with the oldest strike and folds a take into its loop");
        {
            auto c = loopOf (0);
            MidiRecorder rec;
            const uint8_t on[3] { 0x90, 60, 90 }, off[3] { 0x80, 60, 0 }, on2[3] { 0x91, 60, 40 };
            rec.message (c, -50, on, 3, 1);            // before the take: ignored with its note-off
            rec.message (c, -10, off, 3, 1);
            rec.message (c, 50000, on, 3, 1);
            rec.message (c, 50100, on2, 3, 1);          // the same key on another channel
            rec.message (c, 51000, off, 3, 1);
            expectEquals ((int) c.notes.size(), 2);
            expect (rec.holding());
            c.length = 48000;
            rec.fold (c);
            expectEquals (c.notes[0].start, (int64_t) 2000, "the overshoot folds into the loop start");
            expectEquals (c.notes[0].length, (int64_t) 1000);
            rec.message (c, 96000 + 400, on, 3, 2);   // an overdub two loops later
            expectEquals (c.find (3)->start, (int64_t) 400);
            expectEquals (c.find (3)->layer, 2);
            rec.release (c, 97000);
            expect (! rec.holding());
            expectEquals (c.find (2)->length, (int64_t) (97000 - 50100));
            expectEquals ((int) c.visible (1).notes.size(), 2, "an undone overdub's notes are hidden");
        }

        beginTest ("controllers set before a take are its state at its first sample; a late pedal-up is not folded");
        {
            MidiClip c;
            c.length = 10000;
            MidiRecorder rec;
            const uint8_t down[3] { 0xb0, 64, 127 }, up[3] { 0xb0, 64, 0 }, half[3] { 0xb0, 64, 100 };
            const uint8_t bend[3] { 0xe0, 0, 80 }, mod0[3] { 0xb0, 1, 0 }, on[3] { 0x90, 60, 90 };
            rec.message (c, -50, down, 3, 1);
            rec.message (c, -45, bend, 3, 1);
            rec.message (c, -40, mod0, 3, 1);   // at rest: nothing to keep
            rec.message (c, -30, up, 3, 1);
            rec.message (c, -20, half, 3, 1);
            rec.message (c, 100, on, 3, 1);
            expectEquals ((int) c.controls.size(), 2);
            const auto* pedal = findControl (c, 0xb0, 64);
            expect (pedal != nullptr && pedal->at == 0 && pedal->data[2] == 100, "the pedal as it was at the start");
            const auto* bent = findControl (c, 0xe0, 0);
            expect (bent != nullptr && bent->at == 0 && bent->data[2] == 80);
            expect (findControl (c, 0xb0, 1) == nullptr);

            MidiClip empty;
            empty.length = 10000;
            MidiRecorder only;
            only.message (empty, -10, down, 3, 1);
            only.release (empty, 10000);
            expect (findControl (empty, 0xb0, 64) != nullptr, "kept when nothing else was played");

            auto loop = loopOf (0);
            MidiRecorder lr;
            lr.message (loop, 500, down, 3, 1);
            lr.message (loop, 1000, on, 3, 1);
            loop.length = 48000;
            lr.fold (loop);
            lr.message (loop, 60000, up, 3, 1, 48000);   // 12000 samples after the take closed
            const auto* late = loop.controls.empty() ? nullptr : &loop.controls.back();
            expect (late != nullptr && late->data[2] == 0 && late->at == 60000, "after the loop end, where the ring-out is");
            lr.message (loop, 96000 + 700, down, 3, 2);   // an overdub's own pedal folds as before
            expect (findControl (loop, 0xb0, 64) != nullptr);
            bool folded = false;
            for (const auto& k : loop.controls)
                folded = folded || (k.layer == 2 && k.at == 700);
            expect (folded);
        }
    }
};

static MidiEditModelTest midiEditModelTest;

//==============================================================================
class MidiEditRenderTest : public juce::UnitTest
{
public:
    MidiEditRenderTest() : juce::UnitTest ("MidiEditRender", kCategory) {}

    void runTest() override
    {
        beginTest ("the render plays the notes: velocity, trim, a deleted note is silence");
        {
            auto c = loopOf (2 * kSecond);
            const auto a = MidiEdit::addNote (c, 0, kSecond / 20, 60, 110);
            std::vector<float> l, r;
            juce::String error;
            expect (MidiRender::render (c, 48000.0, l, r, error), error);
            expectEquals ((int64_t) l.size(), c.length);
            const auto loud = rms (l, 0, 4800);
            expectGreaterThan (loud, 1.0e-3f);
            expectLessThan (rms (l, kSecond + kSecond / 2, 2 * kSecond), loud * 0.05f, "it has died away by the end");
            expectLessThan ((int) std::abs (onset (l) - 0), 32, "it starts where the note does");

            MidiEdit::setVelocity (c, { a }, 20);
            expect (MidiRender::render (c, 48000.0, l, r, error));
            expectLessThan (rms (l, 0, 4800), loud * 0.8f, "a softer note");

            MidiEdit::setVelocity (c, { a }, 110);
            c.trim = 0.5f;
            expect (MidiRender::render (c, 48000.0, l, r, error));
            expectWithinAbsoluteError (rms (l, 0, 4800), loud * 0.5f, loud * 0.01f);

            MidiEdit::remove (c, { a });
            expect (MidiRender::render (c, 48000.0, l, r, error));
            expectEquals (rms (l, 0, c.length), 0.0f);
        }

        beginTest ("a loop's note held past its end sounds over its start; a Multitrack take's does not");
        {
            auto c = loopOf (kSecond);
            MidiEdit::addNote (c, kSecond - kSecond / 10, kSecond / 4, 64, 100);
            std::vector<float> l, r;
            juce::String error;
            expect (MidiRender::render (c, 48000.0, l, r, error), error);
            expectGreaterThan (rms (l, 0, 4800), 1.0e-3f, "the loop start carries the ring-out");
            c.cyclic = false;
            expect (MidiRender::render (c, 48000.0, l, r, error), error);
            expectEquals (rms (l, 0, 4800), 0.0f);
            expectGreaterThan (rms (l, kSecond - 4000, kSecond), 1.0e-3f);
        }

        beginTest ("a take played on a plugin names it and is not rendered");
        {
            auto c = loopOf (kSecond, "");
            c.instrumentName = "Some Synth";
            std::vector<float> l, r;
            juce::String error;
            expect (! MidiRender::render (c, 48000.0, l, r, error));
            expect (error.contains ("Some Synth"), error);
            expect (! c.renderable());
        }

        beginTest ("a Multitrack take's render stops when it is told to; closing the editor does not wait for all of it");
        {
            auto c = loopOf (600 * kSecond);
            c.cyclic = false;
            for (int i = 0; i < 1200; ++i)
                MidiEdit::addNote (c, i * kSecond / 2, kSecond, 40 + i % 40, 100);
            std::vector<float> l, r;
            juce::String error;
            std::atomic<bool> stop { true };
            expect (! MidiRender::render (c, 48000.0, l, r, error, 4.0, &stop) && error.contains ("stopped"), error);
            expectEquals (rms (l, 0, kSecond), 0.0f, "nothing after the first look");

            using Clock = std::chrono::steady_clock;
            auto from = Clock::now();
            expect (MidiRender::render (c, 48000.0, l, r, error), error);
            const auto whole = Clock::now() - from;
            auto target = std::make_unique<MidiEditTarget>();
            target->load = [&c] { return std::make_shared<MidiClip> (c); };
            auto session = std::make_unique<MidiEditSession> (std::move (target));
            const auto before = session->clip;
            MidiEdit::move (session->clip, MidiEdit::allIds (session->clip), 100, 0);
            session->edited (before);
            session->tick (1000.0, false);
            session->tick (2000.0, false);
            expect (session->status().startsWith ("Rendering"), session->status());
            from = Clock::now();
            session = nullptr;
            expect (Clock::now() - from < whole / 4);
        }
    }
};

static MidiEditRenderTest midiEditRenderTest;

//==============================================================================
class MidiCaptureLoopTest : public juce::UnitTest
{
public:
    MidiCaptureLoopTest() : juce::UnitTest ("MidiCaptureLoop", kCategory) {}

    void runTest() override
    {
        beginTest ("a take on an instrument track keeps its notes where their sound is in the loop");
        {
            KeysRig k (100, true);   // 100 samples of output latency: the take is written that much earlier
            const auto [onAt, offAt] = k.recordTake (0, 12000, 36000, 60, 90);
            expect (k.r.state (0, 0) == ClipState::Playing);
            const auto clip = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            expect (clip != nullptr, "the take has MIDI");
            if (clip == nullptr) return;
            expectEquals (clip->instrument, juce::String ("organ-jazz"));
            expect (clip->cyclic);
            expectEquals (clip->length, k.r.length (0, 0));
            expectEquals ((int) clip->notes.size(), 1);
            const auto& n = clip->notes.front();
            expectEquals ((int) n.pitch, 60);
            expectEquals ((int) n.velocity, 90);
            expectEquals (n.start, onAt - 100 - k.r.anchor (0, 0));
            expectEquals (n.length, offAt - onAt);
            const auto audio = k.r.copyClip (0, 0);
            expectEquals (onset (audio), n.start, "the note sits on its sound");
            expectLessThan (audio[(size_t) (n.end() + 200)], 1.0e-6f);
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        beginTest ("overdub layers add notes; undo hides a layer, redo brings it back, a new layer replaces it");
        {
            KeysRig k;
            k.recordTake (0, 12000, 24000, 60);
            const auto layerAt = [&k] (int note, int64_t at)
            {
                k.r.post (Command::Type::Overdub, 0, 0);
                k.r.block (1);
                k.run (at);
                k.key (0x90, note, 70);
                k.run (4800);
                k.key (0x80, note, 0);
                k.run (kSecond);
                k.r.post (Command::Type::Overdub, 0, 0);
                k.r.block (1);
                k.settle (2 * kSecond);
            };
            layerAt (67, 1000);
            auto clip = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            expect (clip != nullptr && clip->notes.size() == 2);
            if (clip == nullptr || clip->notes.size() != 2) return;
            for (const auto& n : clip->notes)
                expect (n.start >= 0 && n.start < clip->length);
            expectEquals (k.r.slot (0, 0).layerCount.load(), 2);

            k.r.post (Command::Type::Undo, 0, 0);
            k.settle();
            k.settle();
            expectEquals (k.r.slot (0, 0).layerCount.load(), 1);
            expectEquals ((int) MidiTakes::loopClip (k.e(), k.info, 0, 0)->notes.size(), 1, "the undone layer's note is hidden");
            k.r.post (Command::Type::Redo, 0, 0);
            k.settle();
            k.settle();
            expectEquals ((int) MidiTakes::loopClip (k.e(), k.info, 0, 0)->notes.size(), 2);
            k.r.post (Command::Type::Undo, 0, 0);
            k.settle();
            k.settle();
            layerAt (72, 2000);
            clip = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            expectEquals ((int) clip->notes.size(), 2);
            for (const auto& n : clip->notes)
                expect (n.pitch != 67, "the undone layer is gone for good");
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        beginTest ("copies, moves and double / halve take the MIDI along; clear and audio takes have none");
        {
            KeysRig k;
            k.recordTake (0, 6000, 12000, 60);
            expect (k.e().copyClip (0, 0, 0, 1));
            k.settle();
            auto copy = MidiTakes::loopClip (k.e(), k.info, 0, 1);
            expect (copy != nullptr && copy->notes.size() == 1);
            expect (k.e().doubleClipLength (0, 1));
            k.settle();
            k.settle();
            copy = MidiTakes::loopClip (k.e(), k.info, 0, 1);
            expect (copy != nullptr && copy->notes.size() == 2 && copy->length == 2 * k.r.length (0, 0));
            if (copy != nullptr && copy->notes.size() == 2)
                expectEquals (copy->notes[1].start - copy->notes[0].start, k.r.length (0, 0));
            k.r.post (Command::Type::Halve, 0, 1);
            k.settle();
            k.settle();
            copy = MidiTakes::loopClip (k.e(), k.info, 0, 1);
            expect (copy != nullptr && copy->notes.size() == 1);
            expect (k.e().moveClip (0, 1, 1, 2));
            k.settle();
            k.settle();
            expect (MidiTakes::loopClip (k.e(), k.info, 1, 2) != nullptr, "moved with its clip");
            expect (k.info.loopMidi[0][1] == nullptr);
            k.r.post (Command::Type::Clear, 1, 2);
            k.settle();
            expect (k.info.loopMidi[1][2] == nullptr);

            // an audio track's take has none
            k.r.post (Command::Type::Select, 2, 0);
            k.r.block (1);
            k.r.cycle (2, 0);
            k.run (kSecond / 2);
            k.r.cycle (2, 0);
            k.settle (kSecond / 2);
            expect (k.r.state (2, 0) == ClipState::Playing);
            expect (MidiTakes::loopClip (k.e(), k.info, 2, 0) == nullptr);
            expect (MidiTakes::loopEditBlocked (k.e(), k.info, 2, 0).contains ("no MIDI"));
        }

        beginTest ("a sustain pedal held down before the take is in its MIDI: the unedited render sounds like the take");
        {
            KeysRig k;
            k.key (0xb0, 64, 127);
            k.r.block (64);
            k.recordTake (0, 12000, 13000, 60, 100);   // a short key the pedal holds
            k.key (0xb0, 64, 0);
            k.settle();
            const auto clip = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            expect (clip != nullptr);
            if (clip == nullptr) return;
            const auto* pedal = findControl (*clip, 0xb0, 64);
            expect (pedal != nullptr && pedal->at == 0 && pedal->data[2] == 127, "the pedal is down from the first sample");
            const auto* up = clip->controls.empty() ? nullptr : &clip->controls.back();
            expect (up != nullptr && up->data[2] == 0 && up->at > clip->length, "its release came after the take, past the loop end");
            std::vector<float> l, r;
            juce::String error;
            expect (MidiRender::render (*clip, k.e().clipRate(), l, r, error), error);
            const auto take = k.r.copyClip (0, 0);
            const auto held = rms (take, 20000, 40000);
            expectGreaterThan (held, 1.0e-3f);
            expectGreaterThan (rms (l, 20000, 40000), held * 0.5f, "an unedited render sounds like the take");
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        beginTest ("an overdub played on another sound names both; an edit plays every note on the present one");
        {
            KeysRig k;
            k.recordTake (0, 12000, 24000, 60);
            k.overdub (64, 30000);
            auto clip = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            expect (clip != nullptr && clip->renderable(), "an overdub on the same sound can be edited");
            k.e().setTrackInstrument (0, createInstrument (presetIndex ("organ-jazz")));
            k.settle();
            k.overdub (67, 1000);
            clip = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            expect (clip != nullptr && clip->notes.size() == 3);
            if (clip == nullptr) return;
            expect (! clip->renderable(), "the take's preset cannot play the organ's notes");
            expect (clip->instrumentName.contains ("Organ"), clip->instrumentName);
            juce::String error;
            auto state = ProjectState::capture (k.e(), k.info, nullptr, error);
            expect (state != nullptr && state->loops.size() == 1 && state->loops.front().midi != nullptr
                        && ! state->loops.front().midi->renderable(), "undo keeps both names");

            k.r.post (Command::Type::Undo, 0, 0);
            k.settle();
            k.settle();
            clip = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            expect (clip != nullptr && clip->renderable() && clip->notes.size() == 2, "the organ's layer undone");
            expectEquals (clip->instrument, juce::String ("ep-tine"));
            k.overdub (69, 2000);   // the organ again, replacing the undone layer
            clip = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            expect (clip != nullptr && ! clip->renderable());
            if (clip == nullptr) return;
            expect (MidiTakes::applyLoop (k.e(), k.info, 0, 0, *clip, error), error);
            k.settle();
            k.settle();
            clip = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            expect (clip != nullptr && clip->renderable() && clip->notes.size() == 3);
            if (clip != nullptr)
                expectEquals (clip->instrument, juce::String ("organ-jazz"));
        }

        beginTest ("undo and redo of an overdub shorter than the loop keep the MIDI");
        {
            KeysRig k (0, true);
            k.recordTake (0, 12000, 24000, 60);
            k.overdub (67, 1000, 4800, 2000);   // about 8000 samples of a 48000-sample loop
            expectEquals (k.r.slot (0, 0).layerCount.load(), 2);
            expectEquals ((int) MidiTakes::loopClip (k.e(), k.info, 0, 0)->notes.size(), 2);
            k.r.post (Command::Type::Undo, 0, 0);
            k.settle();
            k.settle();
            k.settle();
            expectEquals (k.r.slot (0, 0).layerCount.load(), 1);
            auto clip = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            expect (clip != nullptr && clip->notes.size() == 1, "the undone layer's note is hidden");
            k.r.post (Command::Type::Redo, 0, 0);
            k.settle();
            k.settle();
            k.settle();
            clip = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            expect (clip != nullptr && clip->notes.size() == 2);
            expectEquals (k.r.callbackAllocations, 0LL);
        }
    }
};

static MidiCaptureLoopTest midiCaptureLoopTest;

//==============================================================================
class MidiEditLoopTest : public juce::UnitTest
{
public:
    MidiEditLoopTest() : juce::UnitTest ("MidiEditLoop", kCategory) {}

    void runTest() override
    {
        beginTest ("an edit renders into the playing loop; the cell keeps the edited notes");
        {
            KeysRig k;
            k.recordTake (0, 12000, 24000, 60);
            auto clip = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            expect (clip != nullptr);
            if (clip == nullptr) return;
            MidiEdit::remove (*clip, MidiEdit::allIds (*clip));
            const auto added = MidiEdit::addNote (*clip, 30000, 4800, 64, 100);
            juce::String error;
            expect (MidiTakes::applyLoop (k.e(), k.info, 0, 0, *clip, error), error);
            expect (MidiTakes::loopEditBlocked (k.e(), k.info, 0, 0).isNotEmpty(), "one edit at a time");
            k.settle();
            k.settle();
            const auto now = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            expect (now != nullptr && now->notes.size() == 1);
            if (now == nullptr || now->notes.empty()) return;
            expectEquals (now->notes.front().start, (int64_t) 30000);
            expectEquals ((int) now->notes.front().pitch, 64);
            expect (now->find (added) != nullptr, "the note keeps its id");
            // the loop plays exactly the edit's render: the new note, the old one gone
            std::vector<float> l, r;
            const auto sound = MidiTakes::soundNow (k.e(), k.info, 0, 0, error);
            expect (sound != nullptr, error);
            if (sound == nullptr) return;
            expect (MidiRender::render (*now, *sound, k.e().clipRate(), l, r, error), error);
            expect (k.r.copyClip (0, 0, 0) == l && k.r.copyClip (0, 0, 1) == r, "the loop's audio is the render of its notes");
            expectGreaterThan (rms (l, 30000, 34800), 1.0e-3f);
            expect (MidiTakes::loopEditBlocked (k.e(), k.info, 0, 0).isEmpty());
            expect (k.r.state (0, 0) == ClipState::Playing, "it plays on");
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        beginTest ("save and open keep the MIDI; a project without it opens with plain audio loops");
        {
            KeysRig k;
            k.recordTake (0, 12000, 24000, 62, 77);
            const auto folder = tempProject ("save");
            juce::String error;
            expect (ProjectIO::save (k.e(), k.info, folder, error), error);
            const auto json = juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString());
            expect (json.getProperty ("clips", {})[0].hasProperty ("midi"));

            KeysRig o;
            expect (ProjectIO::load (o.e(), o.info, folder, error), error);
            o.settle();
            const auto clip = MidiTakes::loopClip (o.e(), o.info, 0, 0);
            expect (clip != nullptr && clip->notes.size() == 1);
            if (clip != nullptr && ! clip->notes.empty())
            {
                const auto saved = MidiTakes::loopClip (k.e(), k.info, 0, 0);
                expectEquals (clip->notes.front().start, saved->notes.front().start);
                expectEquals (clip->notes.front().length, saved->notes.front().length);
                expectEquals ((int) clip->notes.front().velocity, 77);
                expectEquals (clip->instrument, juce::String ("ep-tine"));
            }
            expect (o.r.copyClip (0, 0) == k.r.copyClip (0, 0));

            auto old = json.clone();
            for (auto& c : *old.getProperty ("clips", {}).getArray())
                if (auto* obj = c.getDynamicObject())
                    obj->removeProperty ("midi");
            folder.getChildFile (ProjectIO::kProjectFileName).replaceWithText (juce::JSON::toString (old));
            KeysRig p;
            expect (ProjectIO::load (p.e(), p.info, folder, error), error);
            p.settle();
            expect (p.r.state (0, 0) == ClipState::Playing || p.r.state (0, 0) == ClipState::Stopped);
            expect (p.r.copyClip (0, 0) == k.r.copyClip (0, 0), "the audio is as it was");
            expect (MidiTakes::loopClip (p.e(), p.info, 0, 0) == nullptr);
            folder.deleteRecursively();
        }

        beginTest ("project undo brings back the notes with the audio they made");
        {
            KeysRig k;
            k.recordTake (0, 12000, 24000, 60);
            juce::String error;
            auto before = ProjectState::capture (k.e(), k.info, nullptr, error);
            expect (before != nullptr && before->loops.size() == 1 && before->loops.front().midi != nullptr, error);
            if (before == nullptr) return;
            const auto audioBefore = k.r.copyClip (0, 0);
            auto clip = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            MidiEdit::move (*clip, MidiEdit::allIds (*clip), 9600, 0);
            expect (MidiTakes::applyLoop (k.e(), k.info, 0, 0, *clip, error), error);
            k.settle();
            k.settle();
            expectEquals (MidiTakes::loopClip (k.e(), k.info, 0, 0)->notes.front().start, before->loops.front().midi->notes.front().start + 9600);
            expect (before->apply (k.e(), k.info, error), error);
            k.settle();
            k.settle();
            const auto restored = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            expect (restored != nullptr && restored->notes.size() == 1);
            if (restored != nullptr && ! restored->notes.empty())
                expectEquals (restored->notes.front().start, before->loops.front().midi->notes.front().start);
            expect (k.r.copyClip (0, 0) == audioBefore);
        }

        beginTest ("a restored, opened or pasted loop keeps its MIDI when the UI ticks before the audio does");
        {
            KeysRig k;
            k.recordTake (0, 12000, 24000, 60);
            juce::String error;
            auto before = ProjectState::capture (k.e(), k.info, nullptr, error);
            expect (before != nullptr, error);
            if (before == nullptr) return;
            const auto start = before->loops.front().midi->notes.front().start;
            auto clip = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            MidiEdit::move (*clip, MidiEdit::allIds (*clip), 9600, 0);
            expect (MidiTakes::applyLoop (k.e(), k.info, 0, 0, *clip, error), error);
            k.settle();
            k.settle();
            expect (before->apply (k.e(), k.info, error), error);
            MidiTakes::service (k.e(), k.info);   // before the next audio block
            k.settle();
            k.settle();
            auto restored = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            expect (restored != nullptr && restored->notes.size() == 1, "the restored loop keeps its MIDI");
            if (restored != nullptr && ! restored->notes.empty())
                expectEquals (restored->notes.front().start, start);

            const auto folder = tempProject ("tick");
            expect (ProjectIO::save (k.e(), k.info, folder, error), error);
            KeysRig o;
            expect (ProjectIO::load (o.e(), o.info, folder, error), error);
            MidiTakes::service (o.e(), o.info);
            o.settle();
            o.settle();
            expect (MidiTakes::loopClip (o.e(), o.info, 0, 0) != nullptr, "the opened loop keeps its MIDI");
            expect (ProjectIO::save (o.e(), o.info, folder, error), error);
            const auto json = juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString());
            expect (json.getProperty ("clips", {})[0].hasProperty ("midi"), "and saves it again");
            folder.deleteRecursively();

            LoopStacks::Clipboard board;
            expect (LoopStacks::copyLoop (k.e(), k.info, 0, 0, board, error), error);
            expect (board.midi != nullptr);
            expect (LoopStacks::pasteLoop (k.e(), k.info, board, 0, 3, error), error);
            MidiTakes::service (k.e(), k.info);
            k.settle();
            k.settle();
            const auto pasted = MidiTakes::loopClip (k.e(), k.info, 0, 3);
            expect (pasted != nullptr && pasted->notes.size() == 1, "the pasted loop keeps its MIDI");
            if (pasted != nullptr && ! pasted->notes.empty())
                expectEquals (pasted->notes.front().start, start);
            expect (MidiTakes::loopEditBlocked (k.e(), k.info, 0, 3).isEmpty());
        }

        beginTest ("a capture or a save right after an edit's audio is in keeps the edited notes");
        {
            KeysRig k;
            k.recordTake (0, 12000, 24000, 60);
            auto clip = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            MidiEdit::move (*clip, MidiEdit::allIds (*clip), 4800, 0);
            const auto moved = clip->notes.front().start;
            juce::String error;
            expect (MidiTakes::applyLoop (k.e(), k.info, 0, 0, *clip, error), error);
            k.r.block (64);   // the swap is in; the UI has not ticked
            const auto state = ProjectState::capture (k.e(), k.info, nullptr, error);
            expect (state != nullptr && state->loops.size() == 1 && state->loops.front().midi != nullptr,
                    "the captured state keeps the loop's MIDI");
            if (state != nullptr && ! state->loops.empty() && state->loops.front().midi != nullptr)
                expectEquals (state->loops.front().midi->notes.front().start, moved);
            expect (MidiTakes::saveLoop (k.e(), k.info, 0, 0).isObject(), "a save at this moment keeps the MIDI");
        }

        beginTest ("a sample-rate conversion scales the notes, also at exactly twice or half the rate");
        {
            KeysRig k;
            k.recordTake (0, 12000, 24000, 60);
            const auto before = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            expect (before != nullptr && before->notes.size() == 1);
            if (before == nullptr || before->notes.empty()) return;
            juce::String error;
            expect (k.convertTo (96000.0, 48000.0, error), error);
            auto after = MidiTakes::loopClip (k.e(), k.info, 0, 0);
            expect (after != nullptr && after->notes.size() == 1, "one note, not doubled");
            if (after == nullptr || after->notes.empty()) return;
            expectEquals (after->length, k.r.length (0, 0));
            expect (std::abs (after->length - 2 * before->length) <= 2);
            expect (std::abs (after->notes.front().start - 2 * before->notes.front().start) <= 2, juce::String (after->notes.front().start));
            expect (std::abs (after->notes.front().length - 2 * before->notes.front().length) <= 2);

            KeysRig h (0, false, 96000.0);
            h.recordTake (0, 30000, 36000, 60);   // a note in the second half of the take
            const auto high = MidiTakes::loopClip (h.e(), h.info, 0, 0);
            expect (high != nullptr && high->notes.size() == 1);
            if (high == nullptr || high->notes.empty()) return;
            expect (h.convertTo (48000.0, 96000.0, error), error);
            after = MidiTakes::loopClip (h.e(), h.info, 0, 0);
            expect (after != nullptr && after->notes.size() == 1, "the note is kept, not halved away");
            if (after == nullptr || after->notes.empty()) return;
            expectEquals (after->length, h.r.length (0, 0));
            expect (std::abs (after->notes.front().start - high->notes.front().start / 2) <= 2, juce::String (after->notes.front().start));
        }
    }
};

static MidiEditLoopTest midiEditLoopTest;

//==============================================================================
class MidiSongTakeTest : public juce::UnitTest
{
public:
    MidiSongTakeTest() : juce::UnitTest ("MidiSongTake", kCategory) {}

    void runTest() override
    {
        beginTest ("a Multitrack instrument take keeps its MIDI; an edit is one undo step; save and open keep it");
        {
            Rig r;
            r.source = [] (int64_t, int) { return 0.0f; };
            ProjectInfo info;
            SongModel song (*r.engine, info);
            auto& engine = *r.engine;
            expectEquals (song.addTrack ("Keys"), 0);
            expect (song.setInstrumentPreset (0, presetIndex ("ep-tine")));
            engine.setAppMode (AppMode::Song);
            engine.setSelectedSongTrack (0);
            r.post (Command::Type::SetDeviceLatency, 0, 0, 300, 0.0, 100);
            r.block (64);
            expect (engine.startSongRecord (0));
            r.run (512);
            const uint8_t on[3] { 0x90, 60, 100 }, off[3] { 0x80, 60, 0 };
            engine.pushKeyboardMidi (3, on, 3);
            r.run (12000);
            engine.pushKeyboardMidi (3, off, 3);
            r.run (24000);
            engine.stopSongRecord();
            for (int i = 0; i < 50 && song.items().empty(); ++i)
            {
                r.block (64);
                song.serviceRecording();
            }
            expectEquals ((int) song.items().size(), 1);
            if (song.items().empty()) return;
            const auto item = song.items().front();
            expect (item.midi != nullptr, "the take has MIDI");
            if (item.midi == nullptr) return;
            expect (! item.midi->cyclic);
            expectEquals (item.midi->length, item.take->length());
            expectEquals ((int) item.midi->notes.size(), 1);
            const auto& sound = item.take->channels.front();
            const auto noteStart = item.midi->notes.front().start;
            expectLessThan ((int) std::abs (onset (sound) - noteStart), 8, "the note sits on its sound");
            expect (std::abs (item.midi->notes.front().length - 12000) <= 64);
            expect (info.songMidiPending.empty(), "nothing kept once delivered");

            // an edit: the note an octave up and later
            auto edited = std::make_shared<MidiClip> (*item.midi);
            MidiEdit::move (*edited, MidiEdit::allIds (*edited), 4800, 12);
            std::vector<float> L, R;
            juce::String error;
            expect (MidiRender::render (*edited, engine.clipRate(), L, R, error), error);
            auto take = std::make_shared<SongTake>();
            take->channels = { L, R };
            expect (song.midiEditBlocked (item.id).isEmpty());
            expect (song.replaceMidi (item.id, edited, take));
            expectEquals ((int) song.find (item.id)->midi->notes.front().pitch, 72);
            expectLessThan ((int) std::abs (onset (song.find (item.id)->take->channels.front()) - (noteStart + 4800)), 8);
            expect (song.undo());
            expectEquals ((int) song.find (item.id)->midi->notes.front().pitch, 60);
            expect (song.find (item.id)->take == item.take);
            expect (song.redo());
            expectEquals ((int) song.find (item.id)->midi->notes.front().pitch, 72);

            // an editor open while the device changes to another rate and back
            {
                MidiEditSession session (MidiEditTarget::forSongItem (engine, song, item.id, error));
                const auto at = [&] (double rate)
                {
                    const auto from = engine.getSampleRate();
                    engine.audioStopped();
                    engine.prepare (rate, 4096, r.numIn, r.numOut);
                    song.rescale (rate / from);
                    session.tick (rate, false);
                };
                const auto beat = session.target().grid.beat, origin = session.target().grid.origin;
                session.target().grid.division = 3;
                at (96000.0);
                expectEquals (session.target().rate, 96000.0, "it renders at the take's rate");
                expectWithinAbsoluteError (session.target().grid.beat, 2.0 * beat, 2.0);
                expectWithinAbsoluteError (session.target().grid.origin, 2.0 * origin, 4.0);
                expectEquals (session.target().grid.division, 3, "the player's choice");
                at (48000.0);
                expectEquals (session.target().rate, 48000.0);
            }
            expect (song.replaceMidi (item.id, edited, take));

            const auto folder = tempProject ("song");
            expect (ProjectIO::save (engine, info, folder, error), error);
            Rig o;
            ProjectInfo opened;
            expect (ProjectIO::load (*o.engine, opened, folder, error), error);
            expectEquals ((int) opened.songItems.size(), 1);
            if (! opened.songItems.empty())
            {
                const auto& back = opened.songItems.front();
                expect (back.midi != nullptr && back.midi->notes.size() == 1);
                if (back.midi != nullptr && ! back.midi->notes.empty())
                {
                    expectEquals ((int) back.midi->notes.front().pitch, 72);
                    expectEquals (back.midi->notes.front().start, noteStart + 4800);
                }
            }
            folder.deleteRecursively();

            auto reversed = *song.find (item.id);
            reversed.reverse = true;
            expect (song.update (reversed));
            expect (song.midiEditBlocked (item.id).contains ("Reverse"));
            auto bounced = std::make_shared<SongTake>();
            bounced->channels = { L };
            expect (song.replaceTake (item.id, bounced));
            expect (song.find (item.id)->midi == nullptr, "a bounce is audio");
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("a Multitrack take and each loop-region pass start with the controllers as they were");
        {
            Rig r;
            r.source = [] (int64_t, int) { return 0.0f; };
            ProjectInfo info;
            SongModel song (*r.engine, info);
            auto& engine = *r.engine;
            expectEquals (song.addTrack ("Keys"), 0);
            expect (song.setInstrumentPreset (0, presetIndex ("ep-tine")));
            engine.setAppMode (AppMode::Song);
            engine.setSelectedSongTrack (0);
            r.block (64);
            const uint8_t down[3] { 0xb0, 64, 127 }, up[3] { 0xb0, 64, 0 };
            const uint8_t on[3] { 0x90, 60, 100 }, off[3] { 0x80, 60, 0 };
            engine.pushKeyboardMidi (3, down, 3);   // the pedal is down before the take
            r.run (512);
            expect (engine.startSongRecord (0));
            r.run (4800);
            engine.pushKeyboardMidi (3, on, 3);
            r.run (2400);
            engine.pushKeyboardMidi (3, off, 3);
            r.run (24000);
            engine.stopSongRecord();
            for (int i = 0; i < 50 && song.items().empty(); ++i)
            {
                r.block (64);
                song.serviceRecording();
            }
            engine.pushKeyboardMidi (3, up, 3);
            r.block (64);
            expectEquals ((int) song.items().size(), 1);
            if (song.items().empty()) return;
            const auto midi = song.items().front().midi;
            expect (midi != nullptr && midi->notes.size() == 1);
            if (midi == nullptr) return;
            const auto* pedal = findControl (*midi, 0xb0, 64);
            expect (pedal != nullptr && pedal->at == 0 && pedal->data[2] == 127, "the pedal is down from the first sample");

            // the passes of a loop-region take: each starts with the state the one before left
            SongRecording rec;
            rec.songTrack = 0;
            rec.serial = 0x7777;
            const auto event = [&info, &rec] (int64_t at, std::array<uint8_t, 3> data)
            {
                Engine::MidiCaptureEvent e;
                e.kind = Engine::MidiCaptureEvent::Kind::SongMessage;
                e.size = 3;
                e.data = data;
                e.track = 0;
                e.serial = rec.serial;
                e.at = at;
                info.songMidiPending.push_back (e);
            };
            event (-1, { 0xb0, 64, 127 });       // the engine's snapshot: down before the take
            event (1000, { 0x90, 60, 100 });
            event (2000, { 0x80, 60, 0 });
            event (5000, { 0xb0, 64, 0 });
            event (9000, { 0xb0, 64, 127 });     // down again before the pass boundary
            event (9500, { 0xe0, 0, 90 });
            event (12000, { 0x90, 62, 100 });
            event (13000, { 0x80, 62, 0 });
            event (15000, { 0xb0, 64, 0 });
            const auto first = MidiTakes::songTake (engine, info, rec, 0, 10000);
            const auto second = MidiTakes::songTake (engine, info, rec, 10000, 10000);
            expect (first != nullptr && second != nullptr);
            if (first == nullptr || second == nullptr) return;
            expectEquals ((int) first->notes.size(), 1);
            expectEquals ((int) first->controls.size(), 4);
            expect (first->controls.front().at == 0 && first->controls.front().data[2] == 127);
            expectEquals ((int) second->notes.size(), 1);
            expectEquals (second->notes.front().start, (int64_t) 2000);
            const auto* held = findControl (*second, 0xb0, 64);
            expect (held != nullptr && held->at == 0 && held->data[2] == 127, "the pedal pass 1 left down");
            const auto* bent = findControl (*second, 0xe0, 0);
            expect (bent != nullptr && bent->at == 0 && bent->data[2] == 90);
            MidiTakes::forgetSong (info, rec.serial);
        }
    }
};

static MidiSongTakeTest midiSongTakeTest;
