// An edit of a loop's MIDI records the loop again (docs/DESIGN.md "MIDI editing"): its notes through the
// instrument, the effects, the plugins and the pan its track has now. What the notes do not hold is
// known and asked about, and an undo puts the first recording back sample for sample.

#include "TestRig.h"
#include "engine/AmpCab.h"
#include "engine/FxInserts.h"
#include "engine/MixerFx.h"
#include "model/InstrumentTracks.h"
#include "model/MidiEditSession.h"
#include "model/MidiTakes.h"
#include "model/Project.h"
#include "model/ProjectState.h"

#include <juce_core/juce_core.h>

#include <chrono>
#include <cmath>
#include <thread>

namespace
{
using namespace lmtest;
constexpr int64_t kSecond = 48000;
using Audio = std::vector<std::vector<float>>;

/** A hosted plugin instrument: a level while a key is down, louder with every note it has played (what it
    keeps from one render to the next unless it is restarted), `kLate` samples after the note. */
struct Synth final : Instrument
{
    static constexpr int kLate = 64;
    explicit Synth (bool installed = true) : Instrument (InstrumentPresets::defaultIndex()), here (installed) {}
    bool isPlugin() const noexcept override { return true; }
    bool isMissing() const noexcept override { return ! here; }
    const char* displayName() const noexcept override { return here ? "Synth" : "Missing: Synth"; }
    int latencySamples() const noexcept override { return kLate; }
    void prepare (double, int) override {}
    void restart (double, int, bool nonRealtime) override
    {
        held = played = 0;
        level = 0.0f;
        line.fill (0.0f);
        lastOffline = nonRealtime;
        ++restarts;
    }
    int activeVoices() const noexcept override { return held; }
    void panic() noexcept override { held = 0; }
    bool failed() const noexcept override { return broken; }
    void noteOn (int note, float) noexcept override
    {
        ++held;
        ++played;
        pitch = (float) note;
    }
    void noteOff (int) noexcept override { held = std::max (0, held - 1); }
    void sustainChanged (bool) noexcept override {}
    void renderBlock (float* left, float* right, int n) noexcept override
    {
        for (int i = 0; i < n; ++i, at = (at + 1) % line.size())
        {
            level = held > 0 ? 0.1f + 0.02f * (float) played + 0.001f * pitch : std::max (0.0f, level - 0.002f);
            left[i] = right[i] = line[at];
            line[at] = level;
        }
    }
    const bool here;
    static inline bool lastOffline = false;   // (the last one restarted)
    bool broken = false;
    int restarts = 0;

private:
    int held = 0, played = 0;
    float level = 0.0f, pitch = 0.0f;
    std::array<float, (size_t) kLate> line {};
    size_t at = 0;
};

/** A plugin effect: `kLate` samples late at half the level, and louder with every sample it has played. */
struct Half final : FxInserts
{
    static constexpr int kLate = 100;
    Half() { for (auto& line : lines) line.assign ((size_t) kLate, 0.0f); }
    void prepare (double, int) override {}
    void restart (double, int, bool) override
    {
        for (auto& line : lines)
            std::fill (line.begin(), line.end(), 0.0f);
        at = 0;
        ++restarts;
    }
    int latencySamples() const noexcept override { return kLate; }
    void processPoint (int point, float* const* channels, int numChannels, int n) noexcept override
    {
        if (point != (int) InsertPoint::End)
            return;
        for (int i = 0; i < n; ++i, at = (at + 1) % (size_t) kLate)
            for (int c = 0; c < std::min (2, numChannels); ++c)
            {
                std::swap (lines[(size_t) c][at], channels[c][i]);
                channels[c][i] *= 0.5f;
            }
    }
    std::array<std::vector<float>, 2> lines;
    size_t at = 0;
    int restarts = 0;
};

/** The plugin hosting of this test. */
struct Hosting
{
    Hosting() : tracks (InstrumentTracks::pluginHooks()), project (ProjectIO::pluginHooks())
    {
        InstrumentTracks::pluginHooks().save = [] (const Instrument&) { return juce::var ("Synth"); };
        InstrumentTracks::pluginHooks().load = [this] (const juce::var&) -> std::unique_ptr<Instrument>
        {
            ++opened;
            auto synth = std::make_unique<Synth>();
            last = synth.get();
            return synth;
        };
        ProjectIO::pluginHooks() = {};
        ProjectIO::pluginHooks().saveScene = [this] (int, int)
        { return effect.isEmpty() ? juce::var() : juce::var (juce::Array<juce::var> { juce::var (effect) }); };
        ProjectIO::pluginHooks().offline = [] (const juce::var& list, double, juce::StringArray& missing) -> std::shared_ptr<FxInserts>
        {
            if (list[0].toString() == "Half")
                return std::make_shared<Half>();
            missing.add (list[0].toString());
            return {};
        };
    }
    ~Hosting()
    {
        InstrumentTracks::pluginHooks() = tracks;
        ProjectIO::pluginHooks() = project;
    }
    juce::String effect;
    int opened = 0;
    Synth* last = nullptr;
    InstrumentTracks::PluginHooks tracks;
    ProjectIO::PluginHooks project;
};

FxStackConfig louder()
{
    auto fx = trackChain();
    fx[(size_t) TrackSlot::Eq1].bypassed = false;
    fx[(size_t) TrackSlot::Eq1].values[EqParam::Low] = 12.0f;
    return fx;
}

/** Track 0 plays an instrument through the fixed chain; the model is ticked like the app's UI timer. */
struct Keys
{
    explicit Keys (std::unique_ptr<Instrument> instrument = std::make_unique<Synth>(), const FxStackConfig& fx = trackChain())
        : r (48000.0, 20.0, 0, 4)
    {
        r.source = [this] (int64_t, int) { return guitar; };
        for (int t = 0; t < kMaxTracks; ++t)
            e().trackParams (t).monitor.store (false);
        r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
        r.post (Command::Type::SetCountIn, 0, 0, 0);
        r.post (Command::Type::SetMetronome, 0, 0, 0);
        r.post (Command::Type::SetDeviceLatency, 0, 0, 0, 0.0, 0);
        r.post (Command::Type::Select, 0, 0);
        e().setTrackInstrument (0, std::move (instrument));
        e().setTrackChain (0, std::make_unique<MixerFxStack> (fx));
        settle (4800);
    }
    Engine& e() { return *r.engine; }
    void key (uint8_t status, int note, int velocity = 100)
    {
        const uint8_t m[3] { status, (uint8_t) note, (uint8_t) velocity };
        e().pushKeyboardMidi (7, m, 3);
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
    void press() { r.cycle (0, 0); r.block (1); }
    /** A one second take: `note` from 12000 to 24000 samples into it. */
    void take (int note = 60)
    {
        press();
        run (12000);
        key (0x90, note);
        run (12000);
        key (0x80, note);
        run (24000);
        press();
        settle (2 * kSecond);
    }
    /** An overdub that begins under a note struck before it: in its audio, in no note. */
    void overdubUnder (int note)
    {
        key (0x90, note);
        run (4800);
        startOverdub();
        run (4800);
        key (0x80, note);
        run (kSecond);
        startOverdub();
        settle (2 * kSecond);
    }
    void startOverdub()
    {
        r.post (Command::Type::Overdub, 0, 0);
        r.block (1);
    }
    void overdub (int note, int64_t at = 30000)
    {
        startOverdub();
        run (at);
        if (note > 0) key (0x90, note);
        run (4800);
        if (note > 0) key (0x80, note);
        run (kSecond);
        startOverdub();   // (the same command ends it)
        settle (2 * kSecond);
    }
    void step (Command::Type type)
    {
        r.post (type, 0, 0);
        for (int i = 0; i < 3; ++i)
            settle();
    }
    std::shared_ptr<MidiClip> clip() { return MidiTakes::loopClip (e(), info, 0, 0); }
    int gaps() { const auto c = clip(); return c != nullptr ? (int) c->gaps : -1; }
    int layers() const { return r.slot (0, 0).layerCount.load(); }
    Audio audio() const
    {
        Audio a;
        for (int c = 0; c < r.slot (0, 0).channels.load(); ++c)
            a.push_back (r.copyClip (0, 0, c));
        return a;
    }
    bool apply (const MidiClip& edited, juce::String& error)
    {
        const auto ok = MidiTakes::applyLoop (e(), info, 0, 0, edited, error);
        settle();
        settle();
        return ok;
    }
    Rig r;
    ProjectInfo info;
    float guitar = 0.0f;
};

float differ (const Audio& a, const Audio& b, int64_t from = 0)
{
    if (a.size() != b.size() || a.empty() || a.front().size() != b.front().size())
        return 100.0f;
    float d = 0.0f;
    for (size_t c = 0; c < a.size(); ++c)
        for (auto i = (size_t) from; i < a[c].size(); ++i)
            d = std::max (d, std::abs (a[c][i] - b[c][i]));
    return d;
}

float peak (const std::vector<float>& x, int64_t from, int64_t to)
{
    float p = 0.0f;
    for (auto i = std::max<int64_t> (0, from); i < std::min<int64_t> ((int64_t) x.size(), to); ++i)
        p = std::max (p, std::abs (x[(size_t) i]));
    return p;
}

int64_t onset (const std::vector<float>& x, int64_t from = 0)
{
    for (auto i = (size_t) from; i < x.size(); ++i)
        if (std::abs (x[i]) > 0.01f)
            return (int64_t) i;
    return -1;
}

/** The editor's timer, with the engine running on: until `done`, ten seconds at most. */
struct Visit
{
    Visit (Keys& keys, uint8_t acceptedGaps = 0) : k (keys)
    {
        juce::String error;
        auto target = MidiEditTarget::forLoop (k.e(), k.info, 0, 0, error);
        if (target != nullptr)
            session = std::make_unique<MidiEditSession> (std::move (target), acceptedGaps);
    }
    bool until (const std::function<bool()>& done)
    {
        for (int i = 0; i < 5000 && ! done(); ++i)
        {
            session->tick (now += 33.0, false);
            k.settle (256);
            std::this_thread::sleep_for (std::chrono::milliseconds (2));
        }
        return done();
    }
    bool playing() { return until ([this] { return session->status().startsWith ("Playing the"); }); }
    void move (int64_t by, int pitch = 0)
    {
        const auto before = session->clip;
        MidiEdit::move (session->clip, MidiEdit::allIds (session->clip), by, pitch);
        session->edited (before);
        session->tick (now += 33.0, false);
    }
    bool undo() { session->undo(); session->tick (now += 33.0, false); return playing(); }
    bool redo() { session->redo(); session->tick (now += 33.0, false); return playing(); }
    Keys& k;
    std::unique_ptr<MidiEditSession> session;
    double now = 1000.0;
};

/** A target that takes nothing: every edit is refused by the engine. */
struct Refusing
{
    std::unique_ptr<MidiEditTarget> make()
    {
        auto target = std::make_unique<MidiEditTarget>();
        target->load = []
        {
            auto clip = std::make_shared<MidiClip>();
            clip->length = 4800;
            clip->cyclic = true;
            clip->instrument = "ep-tine";
            MidiEdit::addNote (*clip, 100, 400, 60, 100);
            return clip;
        };
        target->blocked = [] { return juce::String(); };
        target->revision = [] { return (uint64_t) 1; };
        target->apply = [this] (std::shared_ptr<const MidiAudio>, juce::String&) { ++tries; return true; };
        target->applying = [] { return false; };
        target->landed = [] { return MidiEditTarget::Landing::Refused; };
        target->sound = [] (const std::shared_ptr<MidiRender::Sound>&, juce::String&)
        {
            auto sound = std::make_shared<MidiRender::Sound>();
            sound->id = "ep-tine";
            return sound;
        };
        target->audio = []
        {
            auto audio = std::make_shared<MidiAudio>();
            audio->channels.assign (2, std::vector<float> (4800, 0.0f));
            return audio;
        };
        return target;
    }
    int tries = 0;
};
} // namespace

//==============================================================================
class MidiEditWetTest : public juce::UnitTest
{
public:
    MidiEditWetTest() : juce::UnitTest ("MidiEditWet", "MidiEdit") {}

    void runTest() override
    {
        sound();
        landing();
        gaps();
        history();
        visits();
    }

private:
    void sound()
    {
        beginTest ("the notes recorded again are the take: instrument, trim, effects, plugins and pan, on the same samples");
        {
            Hosting hosting;
            hosting.effect = "Half";
            Keys k (std::make_unique<Synth>(), louder());
            k.e().setTrackInserts (0, std::make_unique<Half>());
            k.e().trackParams (0).inputTrim.store (0.8f);
            k.e().setPlayPan (0, 0.5f);
            k.settle (9600);
            k.take();
            const auto take = k.audio();
            const auto clip = k.clip();
            expect (clip != nullptr && clip->notes.size() == 1 && clip->gaps == 0);
            if (clip == nullptr || clip->notes.size() != 1) return;
            expectWithinAbsoluteError ((double) onset (take[0]), (double) clip->notes.front().start, 2.0);
            juce::String error;
            expect (k.apply (*clip, error), error);
            const auto again = k.audio();
            expect (take != again, "it was recorded again");
            expectLessThan (differ (take, again), 1.0e-4f);
            expectWithinAbsoluteError (peak (again[0], 0, kSecond), 0.5f * peak (again[1], 0, kSecond), 1.0e-4f, "the pan");
            expect (hosting.opened == 1 && Synth::lastOffline, "its plugin instances need not keep up with real time");
            expect (static_cast<Synth*> (k.e().getTrackInstrument (0))->restarts == 0, "the track's own plays on untouched");

            // later moves of the knobs are in the next edit, not in the notes
            k.e().setPlayPan (0, 0.0f);
            k.settle (4800);
            expect (k.apply (*k.clip(), error), error);
            const auto centred = k.audio();
            expect (centred[0] == centred[1], "the pan as it is set now");
            expectLessThan (differ ({ take[1] }, { centred[1] }), 1.0e-4f);
            k.e().trackParams (0).liveFx.store (false);
            expect (k.apply (*k.clip(), error), error);
            expectLessThan (peak (k.audio()[0], 0, kSecond), 0.7f * peak (centred[0], 0, kSecond), "Live FX off: neither the EQ nor the plugin");
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        beginTest ("one plugin instance renders the same notes the same way each time; one that fails is not recorded");
        {
            Hosting hosting;
            hosting.effect = "Half";
            Keys k;
            k.take();
            juce::String error;
            auto sound = MidiTakes::soundNow (k.e(), k.info, 0, 0, error);
            expect (sound != nullptr, error);
            if (sound == nullptr) return;
            const auto* inserts = sound->inserts.get();
            Audio first (2), second (2);
            expect (MidiRender::render (*k.clip(), *sound, 48000.0, first[0], first[1], error), error);
            sound = MidiTakes::soundNow (k.e(), k.info, 0, 0, error, sound);
            expect (sound != nullptr && sound->inserts.get() == inserts && hosting.opened == 1, "the same instances");
            if (sound == nullptr) return;
            expect (MidiRender::render (*k.clip(), *sound, 48000.0, second[0], second[1], error), error);
            expect (first == second && peak (first[0], 0, kSecond) > 0.01f);

            hosting.last->broken = true;
            expect (! MidiRender::render (*k.clip(), *sound, 48000.0, second[0], second[1], error) && error.contains ("Synth"), error);
            std::atomic<bool> stop { true };
            expect (! MidiRender::render (*k.clip(), *sound, 48000.0, second[0], second[1], error, &stop));
        }

        beginTest ("an echo rings on over the loop start and ends");
        {
            auto fx = trackChain();
            auto& delay = fx[(size_t) TrackSlot::Delay];
            delay.bypassed = false;
            delay.mix = 0.5f;
            delay.values[DelayParam::Time] = 300.0f;
            delay.values[DelayParam::Feedback] = 0.5f;
            MidiClip c;
            c.length = kSecond;
            c.cyclic = true;
            MidiEdit::addNote (c, 40000, 4800, 60, 100);
            MidiRender::Sound s;
            s.id = "organ-jazz";
            s.macros = InstrumentPresets::get (InstrumentPresets::indexOf ("organ-jazz")).macroDefaults;
            Audio dry (2), wet (2);
            juce::String error;
            expect (MidiRender::render (c, s, 48000.0, dry[0], dry[1], error), error);
            s.fx = fx;
            expect (MidiRender::render (c, s, 48000.0, wet[0], wet[1], error), error);
            float repeats = 0.0f;
            for (size_t i = 21000; i < 25000; ++i)   // the second one
                repeats = std::max (repeats, std::abs (wet[0][i] - dry[0][i]));
            expectGreaterThan (repeats, 0.01f);
            s.fx.clear();
            s.left = 0.0f;
            expect (MidiRender::render (c, s, 48000.0, wet[0], wet[1], error), error);
            expect (peak (wet[0], 0, kSecond) == 0.0f && wet[1] == dry[1]);
        }

        beginTest ("why a loop cannot be recorded again now");
        {
            Hosting hosting;
            Keys k;
            k.take();
            juce::String error;
            expect (MidiTakes::soundProblem (k.e(), k.info, 0, 0).isEmpty());
            k.e().trackParams (0).instrumentOn.store (false);
            expect (MidiTakes::soundNow (k.e(), k.info, 0, 0, error) == nullptr && error.contains ("switched off"), error);
            k.e().trackParams (0).instrumentOn.store (true);
            hosting.effect = "Shimmer";
            expect (MidiTakes::soundNow (k.e(), k.info, 0, 0, error) == nullptr && error.contains ("Shimmer"), error);
            k.e().trackParams (0).liveFx.store (false);
            expect (MidiTakes::soundNow (k.e(), k.info, 0, 0, error) != nullptr, "its effects are off, so it is whole without it");
            k.e().trackParams (0).liveFx.store (true);
            hosting.effect = {};
            auto fx = trackChain();
            fx[(size_t) TrackSlot::Amp].bypassed = false;
            fx[(size_t) TrackSlot::Amp].values[AmpParam::Voicing] = (float) kNamVoicing;
            fx[(size_t) TrackSlot::Amp].values[AmpParam::Model] = 12345.0f;
            k.e().setTrackChain (0, std::make_unique<MixerFxStack> (fx));
            k.settle();
            expect (MidiTakes::soundProblem (k.e(), k.info, 0, 0).contains ("amp model"), MidiTakes::soundProblem (k.e(), k.info, 0, 0));
            k.e().setTrackChain (0, std::make_unique<MixerFxStack> (trackChain()));
            k.e().setTrackInstrument (0, std::make_unique<Synth> (false));
            k.settle();
            expect (MidiTakes::soundProblem (k.e(), k.info, 0, 0).contains ("Synth, not on this computer"), MidiTakes::soundProblem (k.e(), k.info, 0, 0));
            k.e().setTrackInstrument (0, nullptr);
            k.settle();
            expect (MidiTakes::soundProblem (k.e(), k.info, 0, 0).contains ("plays no instrument"));
            const auto clip = k.clip();
            expect (clip != nullptr && ! MidiTakes::applyLoop (k.e(), k.info, 0, 0, *clip, error));
        }
    }

    void landing()
    {
        beginTest ("an edit lands on an overdubbed loop, also after an undo of the overdub: every layer plays once");
        for (const bool undone : { false, true })
        {
            Hosting hosting;
            Keys k;
            k.take (60);
            k.overdub (67);
            if (undone)
                k.step (Command::Type::Undo);
            const auto before = k.clip();
            const auto layers = k.layers();
            expect (before != nullptr && before->notes.size() == (undone ? 1u : 2u));
            if (before == nullptr) return;
            auto edited = *before;
            MidiEdit::move (edited, MidiEdit::allIds (edited), 2400, 0);
            juce::String error;
            expect (k.apply (edited, error), error);
            const auto now = k.clip();
            expect (now != nullptr && now->notes.size() == before->notes.size());
            if (now == nullptr) return;
            for (size_t i = 0; i < std::min (now->notes.size(), before->notes.size()); ++i)
                expectEquals (now->notes[i].start, before->notes[i].start + 2400);
            expectEquals (k.layers(), layers, "it plays at the level it had");
            const auto audio = k.audio();
            for (const auto& n : now->notes)
                expectWithinAbsoluteError ((double) onset (audio[0], n.start - 200), (double) n.start, 2.0);
            expect (! k.r.slot (0, 0).canUndo.load() && ! k.r.slot (0, 0).canRedo.load());
            expect (k.r.state (0, 0) == ClipState::Playing);
            k.overdub (72, 6000);
            expectEquals ((int) k.clip()->notes.size(), (int) before->notes.size() + 1, "it can be overdubbed again");
            k.step (Command::Type::Undo);
            expect (k.audio() == audio);

            // the edit has no layer to take back: a hold clears a loop of one layer, as it does a take's,
            // and leaves one that holds an overdub as it is
            expect (k.apply (*k.clip(), error), error);
            expectEquals (k.layers(), layers);
            k.r.post (Command::Type::Action, 0, 0, (int) Action::UndoTrack1);
            k.settle();
            expect (k.r.state (0, 0) == (undone ? ClipState::Empty : ClipState::Playing));
            if (! undone)
                expect (k.layers() == layers && k.audio() == audio);
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        beginTest ("a save or a capture before the model has looked at an undo has the notes of its audio");
        {
            Hosting hosting;
            Keys k;
            k.take (60);
            k.overdub (67);
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("LoopMindNotes", "");
            const auto check = [&] (size_t wanted, const char* why)
            {
                juce::String error;
                const auto now = k.clip();
                expect (now != nullptr && now->notes.size() == wanted, why);
                const auto state = ProjectState::capture (k.e(), k.info, nullptr, error);
                expect (state != nullptr && state->loops.front().midi != nullptr && state->loops.front().midi->notes.size() == wanted, why);
                expect (ProjectIO::save (k.e(), k.info, folder, error), error);
                const auto json = juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString());
                expectEquals ((int) json["clips"][0]["midi"]["notes"].size(), (int) wanted, why);
            };
            check (2, "the take and its overdub");
            k.r.post (Command::Type::Undo, 0, 0);
            k.run (4800);   // no UI tick
            expectEquals (k.layers(), 1);
            check (1, "undone");
            k.r.post (Command::Type::Redo, 0, 0);
            k.run (4800);
            expectEquals (k.layers(), 2);
            check (2, "redone");
            const auto length = k.clip()->length;
            expect (k.e().doubleClipLength (0, 0));
            k.run (4800);
            expectEquals ((int) k.clip()->notes.size(), 4, "both passes");
            expect (k.clip()->length == 2 * length);
            folder.deleteRecursively();
        }

        beginTest ("an overdub played right after an edit landed, before the model has looked, keeps its notes");
        {
            Hosting hosting;
            Keys k;
            k.take();
            juce::String error;
            expect (MidiTakes::applyLoop (k.e(), k.info, 0, 0, *k.clip(), error), error);
            k.run (640);   // it is in; no UI tick
            k.overdub (67);
            expectEquals ((int) k.clip()->notes.size(), 2);
        }

        beginTest ("a layer on another sound does not block an edit: all notes play on the present instrument");
        {
            Hosting hosting;
            Keys k (createInstrument (InstrumentPresets::indexOf ("ep-tine")));
            k.take();
            k.e().setTrackInstrument (0, std::make_unique<Synth>());
            k.settle();
            k.overdub (67);
            Visit v (k);
            expect (v.session != nullptr && v.session->editable());
            if (v.session == nullptr) return;
            expect (v.session->status().contains ("present instrument, Synth"), v.session->status());
            v.move (2400);
            expect (v.playing(), v.session->status());
            expectEquals (k.clip()->instrumentName, juce::String ("Synth"));
            expectEquals ((int) k.clip()->notes.size(), 2);
        }

        beginTest ("a take from before its plugin was found moves onto its sound when the plugin is there");
        {
            Hosting hosting;
            Keys k;
            k.take();
            const auto start = k.clip()->notes.front().start;
            auto early = std::make_shared<MidiClip> (*k.clip());
            early->shift (-Synth::kLate);
            early->early = true;
            const auto audio = k.audio();
            const float* data[] { audio[0].data(), audio[1].data() };
            const auto tag = MidiTakes::newTag();
            expect (k.e().installClip (0, 0, data, 2, (int64_t) audio[0].size(), 0.0, 1, 0, nullptr, tag));
            MidiTakes::restoreLoop (k.info, 0, 0, early, tag);
            k.settle();
            k.settle();
            expect (k.clip() != nullptr && ! k.clip()->early);
            if (k.clip() != nullptr)
                expectEquals (k.clip()->notes.front().start, start);
        }
    }

    void gaps()
    {
        beginTest ("a take that begins under a ringing note holds audio its notes do not describe; one that begins in silence does not");
        {
            Hosting hosting;
            Keys k;
            k.take();
            expectEquals (k.gaps(), 0);
            k.step (Command::Type::Clear);
            k.key (0x90, 48);
            k.run (4800);
            k.press();
            k.run (12000);
            k.key (0x80, 48);
            k.key (0x90, 60);
            k.run (12000);
            k.key (0x80, 60);
            k.run (24000);
            k.press();
            k.settle (2 * kSecond);
            expectEquals (k.gaps(), (int) MidiGap::kOtherAudio);
            // saved, opened, and gone with an edit
            const auto saved = MidiJson::fromVar (juce::JSON::parse (juce::JSON::toString (MidiTakes::saveLoop (k.e(), k.info, 0, 0))));
            expect (saved != nullptr && saved->gaps == MidiGap::kOtherAudio);
            juce::String error;
            const auto state = ProjectState::capture (k.e(), k.info, nullptr, error);
            expect (k.apply (*k.clip(), error), error);
            expectEquals (k.gaps(), 0);
            expect (state != nullptr && state->apply (k.e(), k.info, error), error);
            k.settle();
            k.settle();
            expectEquals (k.gaps(), (int) MidiGap::kOtherAudio, "the project's undo brings it back with the audio");
        }

        beginTest ("the take's own last note may ring under an overdub; an overdub of a guitar is known until it is undone");
        {
            Hosting hosting;
            Keys k;
            k.press();
            k.run (24000);
            k.key (0x90, 60);
            k.run (24000);
            k.press();
            k.startOverdub();
            k.run (4800);
            k.key (0x80, 60);
            k.run (kSecond);
            k.startOverdub();
            k.settle (2 * kSecond);
            expectEquals (k.gaps(), 0);

            k.e().setTrackInstrument (0, nullptr);
            k.settle();
            k.guitar = 0.2f;
            k.overdub (0);
            k.guitar = 0.0f;
            expectEquals (k.gaps(), (int) MidiGap::kOtherAudio);
            k.step (Command::Type::Undo);
            expectEquals (k.gaps(), 0);
            k.step (Command::Type::Redo);
            expectEquals (k.gaps(), (int) MidiGap::kOtherAudio);
            k.step (Command::Type::Undo);
            k.e().setTrackInstrument (0, std::make_unique<Synth>());
            k.settle();
            k.overdub (64);
            expectEquals (k.gaps(), 0, "another overdub took its place");
            expect (k.e().copyClip (0, 0, 1, 1));
            k.settle();
            expect (MidiTakes::loopClip (k.e(), k.info, 1, 1) != nullptr);
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        beginTest ("the instrument taken out during an overdub, and feedback under 100 %");
        {
            Hosting hosting;
            Keys k;
            k.take();
            k.startOverdub();
            k.run (12000);
            k.e().setTrackInstrument (0, nullptr);
            k.run (kSecond);
            k.startOverdub();
            k.settle (2 * kSecond);
            expectEquals (k.gaps(), (int) MidiGap::kOtherAudio);
            k.step (Command::Type::Undo);
            expectEquals (k.gaps(), 0);
            k.e().setTrackInstrument (0, std::make_unique<Synth>());
            k.r.post (Command::Type::SetFeedback, 0, 0, 0, 0.5);
            k.settle (9600);
            expectEquals (k.gaps(), 0);
            k.overdub (67);
            expectEquals (k.gaps(), (int) MidiGap::kFadedLayers);
            expect (k.e().copyClip (0, 0, 0, 1));
            k.settle();
            const auto copy = MidiTakes::loopClip (k.e(), k.info, 0, 1);
            expect (copy != nullptr && copy->gaps == MidiGap::kFadedLayers, "a copy holds the same");
            k.step (Command::Type::Undo);
            expectEquals (k.gaps(), 0);
        }

        beginTest ("messages lost because the model did not look for too long");
        {
            Hosting hosting;
            Keys k;
            k.press();
            for (int i = 0; i < 5000; ++i)
            {
                k.key (0xb0, 1, i % 128);
                if (i % 16 == 15)
                    k.run (64);
            }
            expect (k.e().midiCaptureDrops() > 0);
            k.run (24000);
            k.press();
            k.settle (2 * kSecond);
            expectEquals (k.gaps(), (int) MidiGap::kOtherAudio);
        }

        beginTest ("a loop with overdubs from an older project may hold other audio; one saved now says what it holds");
        for (const int version : { 0, 3 })
        {
            Keys k (createInstrument (InstrumentPresets::indexOf ("ep-tine")));
            k.take();
            k.overdub (67);
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getChildFile ("LoopMindMidiEditWet-" + juce::Uuid().toString());
            juce::String error;
            expect (ProjectIO::save (k.e(), k.info, folder, error), error);
            if (version > 0)
            {
                const auto file = folder.getChildFile (ProjectIO::kProjectFileName);
                const auto root = juce::JSON::parse (file.loadFileAsString());
                root.getDynamicObject()->setProperty ("version", version);
                for (auto& entry : *root.getProperty ("clips", {}).getArray())
                    entry.getDynamicObject()->removeProperty ("printedFx");
                file.replaceWithText (juce::JSON::toString (root));
            }
            Keys o;
            expect (ProjectIO::load (o.e(), o.info, folder, error), error);
            o.settle();
            o.settle();
            expectEquals (o.gaps(), version > 0 ? (int) MidiGap::kMaybeOther : 0);
            folder.deleteRecursively();
        }

        beginTest ("what the player is asked");
        {
            expect (midiGapQuestion (MidiGap::kOtherAudio).startsWith ("This loop also holds audio its notes do not describe."));
            expect (! midiGapQuestion (MidiGap::kOtherAudio).contains ("full level"));
            expect (midiGapQuestion (MidiGap::kFadedLayers).contains ("full level"));
            expect (midiGapQuestion (MidiGap::kMaybeOther).contains ("may also hold"));
        }
    }

    void history()
    {
        beginTest ("the history keeps the audio of what sounded, the first recording always");
        {
            const auto of = [] (float value)
            {
                auto a = std::make_shared<MidiAudio>();
                a->channels.assign (1, std::vector<float> (1000, value));
                return a;
            };
            MidiHistory h (10000);   // two and a half recordings
            MidiClip c;
            std::vector<uint64_t> ids;
            for (int i = 0; i < 4; ++i)
            {
                if (i > 0)
                    h.push (c);
                ids.push_back (h.present());
                h.sounded (h.present(), of ((float) i));
            }
            expect (h.hasAudio (ids[0]) && ! h.hasAudio (ids[1]) && ! h.hasAudio (ids[2]) && h.hasAudio (ids[3]));
            expect (h.audioBytes() <= 10000);
            expect (h.undo (c) && h.audio() == nullptr && h.undo (c) && h.undoHasAudio() && h.undo (c));
            expect (h.audio() != nullptr && h.audio()->channels[0][0] == 0.0f && h.present() == ids[0]);
            for (size_t i = 0; i < MidiHistory::kMaxSteps + 50; ++i)
                h.push (c);
            int steps = 0;
            while (h.undo (c))
                ++steps;
            expectEquals (steps, (int) MidiHistory::kMaxSteps);
            expect (h.present() == ids[0] && h.audio() != nullptr, "the first recording is still there");
        }
    }

    void visits()
    {
        beginTest ("undo in the editor puts the recording back sample for sample, with what its notes do not hold");
        {
            Hosting hosting;
            Keys k;
            k.take();
            k.r.post (Command::Type::SetFeedback, 0, 0, 0, 0.5);
            k.settle (9600);
            k.overdub (67);
            const auto recording = k.audio();
            expectEquals (k.gaps(), (int) MidiGap::kFadedLayers);
            {
                Visit v (k);
                expect (v.session != nullptr && ! v.session->editable(), "not before the player was asked");
            }
            Visit v (k, MidiGap::kFadedLayers);
            expect (v.session != nullptr && v.session->editable(), v.session != nullptr ? v.session->status() : juce::String());
            if (v.session == nullptr) return;
            v.move (2400);
            expect (v.playing(), v.session->status());
            const auto edit = k.audio();
            expect (edit != recording);
            expectEquals (k.gaps(), 0);
            v.move (0, 5);
            expect (v.until ([&] { return k.audio() != edit; }) && v.playing(), v.session->status());
            const auto second = k.audio();

            // the knob moved since: a step back is not a new render
            k.e().setPlayPan (0, -1.0f);
            k.settle (4800);
            expect (v.undo() && v.until ([&] { return k.audio() == edit; }), "the first edit as it sounded");
            v.session->undo();
            expect (v.until ([&] { return k.audio() == recording; }), "the recording, exactly");
            expect (v.until ([&] { return k.gaps() == (int) MidiGap::kFadedLayers; }));
            expect (v.playing() && ! v.session->canUndo(), v.session->status());
            v.session->redo();
            v.session->redo();
            expect (v.until ([&] { return k.audio() == second; }));

            // with the instrument gone the notes are read-only, and the recording still comes back
            expect (v.playing());
            k.e().setTrackInstrument (0, nullptr);
            expect (v.until ([&] { return ! v.session->editable(); }));
            expect (v.session->canUndo());
            v.session->undo();
            v.session->undo();
            expect (v.until ([&] { return k.audio() == recording; }), v.session->status());
            v.session->requestClose();
            expect (v.until ([&] { return v.session->closed(); }));
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        beginTest ("an overdub while the editor is open: the notes are read again, and nothing it holds is lost unasked");
        {
            Hosting hosting;
            Keys k;
            k.take();
            Visit v (k);
            if (v.session == nullptr) { expect (false); return; }
            k.overdub (67);
            expect (v.until ([&] { return v.session->clip.notes.size() == 2; }));
            expect (v.session->editable(), v.session->status());
            v.move (1200);
            expect (v.playing(), v.session->status());
            k.overdubUnder (48);
            const auto held = k.audio();
            expect (v.until ([&] { return ! v.session->editable(); }), "asked first");
            expect (v.session->status().contains ("do not describe"), v.session->status());
            expect (k.audio() == held);
            v.session->requestClose();
            expect (v.until ([&] { return v.session->closed(); }));
        }

        beginTest ("what the player agreed to lose is the audio they were asked about: an overdub since then is asked about too");
        for (const bool edited : { false, true })
        {
            Hosting hosting;
            Keys k;
            k.key (0x90, 48);   // rings into the take
            k.run (4800);
            k.press();
            k.run (4800);
            k.key (0x80, 48);
            k.run (12000);
            k.key (0x90, 60);
            k.run (4800);
            k.key (0x80, 60);
            k.run (24000);
            k.press();
            k.settle (2 * kSecond);
            expectEquals (k.gaps(), (int) MidiGap::kOtherAudio);
            Visit v (k, MidiGap::kOtherAudio);
            expect (v.session != nullptr && v.session->editable());
            if (v.session == nullptr) return;
            if (edited)
            {
                v.move (2400);
                expect (v.playing(), v.session->status());
                expect (v.undo() && v.until ([&] { return k.gaps() == (int) MidiGap::kOtherAudio; }));
                expect (v.session->editable());
            }
            k.overdubUnder (50);
            const auto held = k.audio();
            expect (v.until ([&] { return ! v.session->editable(); }), "asked again");
            expect (v.session->status().contains ("do not describe"), v.session->status());
            expect (k.audio() == held);
            // opened again, and answered
            Visit again (k, MidiGap::kOtherAudio);
            expect (again.session != nullptr && again.session->editable());
        }

        beginTest ("closing while the audio device is stopped: later edits than the one it waits for are not dropped unasked");
        for (const int later : { 0, 1, 2 })   // none; two more moves; an undo of the first
        {
            Hosting hosting;
            Keys k;
            k.take();
            const auto start = k.clip()->notes.front().start;
            const auto recording = k.audio();
            Visit v (k);
            if (v.session == nullptr) { expect (false); return; }
            const auto wait = [&]   // the UI runs on, the device does not
            {
                for (int i = 0; i < 5000 && k.info.loopMidi[0][0]->pendingTag == 0; ++i)
                {
                    v.session->tick (v.now += 33.0, false);
                    MidiTakes::service (k.e(), k.info);
                    std::this_thread::sleep_for (std::chrono::milliseconds (2));
                }
                expect (k.info.loopMidi[0][0]->pendingTag != 0, "it is on its way");
                v.now += 4000.0;
            };
            const auto close = [&] { v.session->requestClose(); v.session->tick (v.now += 33.0, false); return v.session->closed(); };
            v.move (2400);
            wait();
            if (later == 1)
            {
                v.move (600);
                v.move (600);
            }
            else if (later == 2)
                v.session->undo();
            expect (close() == (later == 0), v.session->status());
            if (later == 0)
            {
                k.settle();
                k.settle();
                expectEquals (k.clip()->notes.front().start, start + 2400, "the engine had it");
                continue;
            }
            expect (v.session->status().contains ("not running"), v.session->status());
            expect (v.playing(), v.session->status());
            if (later == 1)
                expectEquals (k.clip()->notes.front().start, start + 3600, "the device runs again: all of it");
            else
                expect (k.audio() == recording);

            // left out knowingly
            v.move (300);
            wait();
            v.move (300);
            expect (! close(), "it says so first");
            v.move (300);
            expect (! close(), "and again for another edit");
            expect (close());
        }

        beginTest ("the device changes its rate while the editor is open: the edit is recorded at the loop's new rate");
        {
            Keys k (createInstrument (InstrumentPresets::indexOf ("ep-tine")), louder());
            k.take();
            Visit v (k);
            if (v.session == nullptr) { expect (false); return; }
            const auto beat = v.session->target().grid.beat;
            v.session->target().grid.division = 3;
            const auto from = k.e().getSampleRate();
            k.e().audioStopped();
            k.e().prepare (44100.0, 4096, k.r.numIn, k.r.numOut);
            ProjectIO::deviceRateChanged (k.e(), from);
            juce::String error;
            for (int i = 0; i < 10; ++i)
            {
                k.settle (512);
                ProjectIO::convertClips (k.e(), k.info, error);
                v.session->tick (v.now += 33.0, false);
            }
            expect (error.isEmpty(), error);
            expectEquals ((juce::int64) v.session->clip.length, (juce::int64) k.r.length (0, 0));
            expectWithinAbsoluteError ((double) k.r.length (0, 0), 44100.0, 100.0);
            expectEquals (v.session->target().rate, 44100.0);
            expectWithinAbsoluteError (v.session->target().grid.beat, beat * 44100.0 / 48000.0, 0.1);   // (the loop has whole samples)
            expectEquals (v.session->target().grid.division, 3, "the player's choice");
            v.move (2400);
            expect (v.playing(), v.session->status());
            const auto sound = MidiTakes::soundNow (k.e(), k.info, 0, 0, error);
            expect (sound != nullptr && sound->rate == 44100.0, error);
            if (sound == nullptr) return;
            Audio expected (2);
            expect (MidiRender::render (*k.clip(), *sound, 44100.0, expected[0], expected[1], error), error);
            expect (k.audio() == expected);
        }

        beginTest ("while another loop records, an edit waits until the project's undo has the recording");
        for (const bool leave : { false, true })
        {
            Hosting hosting;
            Keys k;
            ProjectHistory project;
            juce::String error;
            expect (project.push (k.e(), k.info, error), error);
            k.take();
            const auto recording = k.audio();
            k.r.cycle (1, 0);
            k.settle (4800);
            expect (k.r.state (1, 0) == ClipState::Recording);
            Visit v (k);
            v.session->keepOriginal = [&] { return project.holdsLoop (k.e(), 0, 0) || project.push (k.e(), k.info, error); };
            v.move (2400);
            expect (v.until ([&] { return v.session->status().startsWith ("Waiting: Undo"); }), v.session->status());
            k.settle();
            expect (k.audio() == recording && v.session->editPending() && v.session->editOnItsWay());
            v.session->requestClose();
            expect (v.until ([&] { return v.session->status().contains ("Close again to leave it out"); }), v.session->status());
            expect (! v.session->closed(), "never dropped unasked");
            if (leave)
            {
                v.session->requestClose();
                expect (v.session->closed() && k.audio() == recording);
                continue;
            }
            k.r.cycle (1, 0);
            expect (v.playing(), v.session->status());
            expect (k.r.state (1, 0) == ClipState::Playing && k.audio() != recording && ! v.session->editPending());
            error.clear();   // (it holds why the captures while the other loop recorded were refused)
            expect (project.push (k.e(), k.info, error), error);
            expect (project.step (false, k.e(), k.info, error), error);
            k.settle();
            k.settle();
            expect (k.audio() == recording, "the project's undo brings it back, sample for sample");
        }

        beginTest ("Edit MIDI on another loop never leaves a waiting edit out, however often it is chosen");
        {
            Hosting hosting;
            Keys k;
            ProjectHistory project;
            juce::String error;
            expect (project.push (k.e(), k.info, error), error);
            k.take();
            const auto start = k.clip()->notes.front().start;
            const auto recording = k.audio();
            k.r.cycle (1, 0);
            k.settle (4800);
            Visit v (k);
            if (v.session == nullptr) { expect (false); return; }
            v.session->keepOriginal = [&] { return project.holdsLoop (k.e(), 0, 0) || project.push (k.e(), k.info, error); };
            v.move (2400);
            expect (v.until ([&] { return v.session->status().startsWith ("Waiting: Undo"); }), v.session->status());
            const auto another = [&]   // the other cell's Edit MIDI, and the quarter of a second it gives this editor
            {
                v.session->requestCloseWhenIn();
                for (int i = 0; i < 20; ++i)
                {
                    v.session->tick (v.now += 33.0, false);
                    k.settle (256);
                }
                return v.session->closed();
            };
            for (int i = 0; i < 3; ++i)
            {
                expect (! another() && v.session->editPending() && v.session->editOnItsWay(), "it waits on");
                expect (v.session->waitingNote().contains ("Waiting: Undo cannot keep this loop"), v.session->waitingNote());
            }
            // the player's own Close still says first what a second one would leave out
            v.session->requestClose();
            expect (v.until ([&] { return v.session->status().contains ("Close again to leave it out"); }), v.session->status());
            expect (! another() && ! another() && v.session->editPending(), "told about Close, not about another loop");
            expect (k.audio() == recording);
            k.r.cycle (1, 0);
            expect (v.until ([&] { return v.session->closed(); }), v.session->status());
            expectEquals (k.clip()->notes.front().start, start + 2400, "it landed, then the editor closed");
            expect (k.audio() != recording);

            // nothing is waiting: it makes room at once. A further change of the notes takes the request back.
            Visit idle (k), busy (k);
            idle.session->requestCloseWhenIn();
            idle.session->tick (idle.now += 33.0, false);
            expect (idle.session->closed());
            busy.move (300);
            busy.session->requestCloseWhenIn();
            busy.move (300);
            expect (busy.playing() && ! busy.session->closed(), busy.session->status());
            expectEquals (k.clip()->notes.front().start, start + 3000);
        }

        beginTest ("with the audio device stopped, or an edit refused, another loop's Edit MIDI leaves nothing out either");
        {
            Hosting hosting;
            Keys k;
            k.take();
            const auto start = k.clip()->notes.front().start;
            Visit v (k);
            if (v.session == nullptr) { expect (false); return; }
            v.move (2400);
            for (int i = 0; i < 5000 && k.info.loopMidi[0][0]->pendingTag == 0; ++i)
            {
                v.session->tick (v.now += 33.0, false);
                MidiTakes::service (k.e(), k.info);
                std::this_thread::sleep_for (std::chrono::milliseconds (2));
            }
            expect (k.info.loopMidi[0][0]->pendingTag != 0, "it is on its way");
            v.move (600);
            v.now += 4000.0;
            for (int i = 0; i < 3; ++i)
            {
                v.session->requestCloseWhenIn();
                v.session->tick (v.now += 33.0, false);
                expect (! v.session->closed() && v.session->editPending());
                expect (v.session->waitingNote().contains ("not running") && ! v.session->waitingNote().contains ("Close again"),
                        v.session->waitingNote());
            }
            expect (v.until ([&] { return v.session->closed(); }), v.session->status());
            expectEquals (k.clip()->notes.front().start, start + 3000, "the device runs again: all of it, then it closes");

            Refusing refusing;
            MidiEditSession s (refusing.make());
            const auto before = s.clip;
            MidiEdit::move (s.clip, MidiEdit::allIds (s.clip), 480, 0);
            s.edited (before);
            double now = 1000.0;
            for (int i = 0; i < 5000 && ! s.status().contains ("did not accept"); ++i)
            {
                s.tick (now += 33.0, false);
                std::this_thread::sleep_for (std::chrono::milliseconds (1));
            }
            for (int i = 0; i < 3; ++i)
            {
                s.requestCloseWhenIn();
                s.tick (now += 33.0, false);
                expect (! s.closed() && s.waitingNote().contains ("did not accept"), s.waitingNote());
            }
            s.requestClose();
            s.tick (now += 33.0, false);
            expect (s.closed(), "the player's own Close");
        }

        beginTest ("a save can tell whether the notes on screen are in the loop");
        {
            Hosting hosting;
            Keys k;
            k.take();
            Visit v (k);
            expect (! v.session->editPending());
            v.move (2400);
            expect (v.session->editPending() && v.session->editOnItsWay(), "rendering");
            expect (v.playing() && ! v.session->editPending(), "it plays");

            Refusing refusing;
            MidiEditSession stuck (refusing.make());
            const auto before = stuck.clip;
            MidiEdit::move (stuck.clip, MidiEdit::allIds (stuck.clip), 480, 0);
            stuck.edited (before);
            double now = 0.0;
            for (int i = 0; i < 5000 && stuck.editOnItsWay(); ++i)
            {
                stuck.tick (now += 33.0, false);
                std::this_thread::sleep_for (std::chrono::milliseconds (2));
            }
            expect (stuck.editPending() && ! stuck.editOnItsWay(), "refused: only the player can say what becomes of it");
            stuck.leaveOut();
            expect (! stuck.editPending());
            const auto again = stuck.clip;
            MidiEdit::move (stuck.clip, MidiEdit::allIds (stuck.clip), 480, 0);
            stuck.edited (again);
            expect (stuck.editPending(), "what was agreed was about that edit only");
        }

        beginTest ("closing applies the last edit first");
        {
            Hosting hosting;
            Keys k;
            k.take();
            const auto start = k.clip()->notes.front().start;
            Visit v (k);
            if (v.session == nullptr) { expect (false); return; }
            v.move (2400);
            v.session->requestClose();
            expect (v.until ([&] { return v.session->closed(); }));
            expectEquals (k.clip()->notes.front().start, start + 2400);
        }

        beginTest ("an edit that is refused five times stops, says why, and the editor closes");
        {
            Refusing refusing;
            MidiEditSession s (refusing.make());
            const auto before = s.clip;
            MidiEdit::move (s.clip, MidiEdit::allIds (s.clip), 100, 0);
            s.edited (before);
            double now = 1000.0;
            const auto run = [&]
            {
                for (int i = 0; i < 3000 && ! s.closed() && ! s.status().contains ("did not accept"); ++i)
                {
                    s.tick (now += 33.0, false);
                    std::this_thread::sleep_for (std::chrono::milliseconds (1));
                }
            };
            run();
            expect (s.status().contains ("did not accept"), s.status());
            expectEquals (refusing.tries, MidiEditSession::kMaxRefusals);
            for (int i = 0; i < 100; ++i)
                s.tick (now += 33.0, false);
            expectEquals (refusing.tries, MidiEditSession::kMaxRefusals, "it stopped");
            const auto again = s.clip;
            MidiEdit::move (s.clip, MidiEdit::allIds (s.clip), 100, 0);
            s.edited (again);
            s.requestClose();
            s.tick (now += 33.0, false);
            run();
            expectEquals (refusing.tries, 2 * MidiEditSession::kMaxRefusals, "a new change tries again");
            expect (! s.closed(), "the player sees it");
            s.requestClose();
            s.tick (now += 33.0, false);
            expect (s.closed());
        }
    }
};

static MidiEditWetTest midiEditWetTest;
