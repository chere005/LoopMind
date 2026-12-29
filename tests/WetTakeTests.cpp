// An instrument's take is what was heard (docs/DESIGN.md "Instrument tracks"): its live FX, its
// plugins and its pan are in the audio, whatever is monitored and whatever is changed afterwards.

#include "TestRig.h"
#include "engine/FxInserts.h"
#include "engine/LoopRegion.h"
#include "engine/MixerFx.h"
#include "model/InstrumentTracks.h"
#include "model/MidiTakes.h"
#include "model/Project.h"
#include "model/SceneState.h"

#include <juce_core/juce_core.h>

#include <cmath>

namespace
{
using namespace lmtest;
constexpr double kRate = 48000.0;

/** A plugin rack with one plugin: a gain and a delay it reports. Counts the calls it gets. */
struct Plugin final : FxInserts
{
    explicit Plugin (float g, int l = 0) : gain (g), latency (l) {}
    void prepare (double, int) override
    {
        for (auto& line : lines)
            line.assign ((size_t) latency + 1, 0.0f);
        at = 0;
    }
    int latencySamples() const noexcept override { return latency; }
    void processPoint (int point, float* const* channels, int numChannels, int n) noexcept override
    {
        if (point != 1)
            return;
        ++calls;
        const auto size = (size_t) latency + 1;
        for (int i = 0; i < n; ++i)
        {
            for (int c = 0; c < std::min (2, numChannels); ++c)
            {
                lines[(size_t) c][at] = channels[c][i] * gain;
                channels[c][i] = lines[(size_t) c][(at + 1) % size];
            }
            at = (at + 1) % size;
        }
    }
    const float gain;
    const int latency;
    std::array<std::vector<float>, 2> lines;
    size_t at = 0;
    int64_t calls = 0;
};

/** A hosted reverb as the engine sees it: repeats half a second apart, and a prepare at the rate it
    already runs at leaves what is in it (HostedPlugin::prepare). */
struct KeepsItsHistory final : FxInserts
{
    void prepare (double sampleRate, int) override
    {
        if (sampleRate == rate)
            return;
        rate = sampleRate;
        for (auto& line : lines)
            line.assign ((size_t) (0.5 * sampleRate), 0.0f);
        at = 0;
    }
    int latencySamples() const noexcept override { return 0; }
    void processPoint (int point, float* const* channels, int numChannels, int n) noexcept override
    {
        if (point != 1)
            return;
        for (int i = 0; i < n; ++i)
        {
            for (int c = 0; c < std::min (2, numChannels); ++c)
            {
                const auto old = lines[(size_t) c][at];
                lines[(size_t) c][at] = channels[c][i] + 0.6f * old;
                channels[c][i] += old;
            }
            at = (at + 1) % lines[0].size();
        }
    }
    double rate = 0.0;
    std::array<std::vector<float>, 2> lines;
    size_t at = 0;
};

FxStackConfig louder()
{
    auto fx = trackChain();
    fx[(size_t) TrackSlot::Eq1].bypassed = false;
    fx[(size_t) TrackSlot::Eq1].values[EqParam::Low] = 12.0f;
    return fx;
}

FxStackConfig echo (bool on = true)
{
    auto fx = trackChain();
    auto& delay = fx[(size_t) TrackSlot::Delay];
    delay.bypassed = ! on;
    delay.mix = 0.5f;
    delay.values[DelayParam::Time] = 300.0f;
    delay.values[DelayParam::Feedback] = 0.5f;
    return fx;
}

float tone (int64_t n) { return 0.2f * (float) std::sin (juce::MathConstants<double>::twoPi * 110.0 * (double) n / kRate); }

/** Track 0 is an instrument track with the fixed chain; what the outputs play is kept by transport
    position. The device plays 480 samples late. */
struct Keys
{
    static constexpr int kOutput = 480;
    explicit Keys (std::function<float (int64_t)> signal, const FxStackConfig& fx = trackChain(), int tracks = 2)
        : r (kRate, 20.0, 0, tracks)
    {
        r.sizes = { 64, 13, 200 };
        r.source = [] (int64_t, int) { return 0.0f; };
        r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
        r.post (Command::Type::SetDeviceLatency, 0, 0, 0, 0.0, kOutput);
        r.post (Command::Type::Select, 0, 0);
        for (int t = 0; t < kMaxTracks; ++t)
            e().trackParams (t).monitor.store (t == 0);
        auto owned = std::make_unique<SignalInstrument> (std::move (signal));
        instrument = owned.get();
        e().setTrackInstrument (0, std::move (owned));
        e().setTrackChain (0, std::make_unique<MixerFxStack> (fx));
        r.onBlock = [this] (int n)
        {
            if (! r.engine->transport().running.load())
                return;
            const auto end = r.pos();
            for (int c = 0; c < 2; ++c)
            {
                heard[c].resize ((size_t) end, 0.0f);
                for (int i = 0; i < n; ++i)
                    if (end - n + i >= 0)
                        heard[c][(size_t) (end - n + i)] = r.out[(size_t) c][(size_t) i];
            }
        };
        r.run (4800);
    }
    Engine& e() { return *r.engine; }
    MixerFxStack& chain() { return *dynamic_cast<MixerFxStack*> (e().getTrackChain (0)); }
    void plugin (float gain, int latency = 0)
    {
        e().setTrackInserts (0, std::make_unique<Plugin> (gain, latency));
    }
    void begin (int scene = 0)
    {
        r.cycle (0, scene);
        r.block (1);
    }
    /** Closes the take on this sample. With `note`, new notes follow at once: its end is faded and
        no tail is recorded, so everything but its first 10 ms is one pass of what was played. */
    void close (int scene = 0, bool note = true)
    {
        r.cycle (0, scene);
        r.block (1);
        for (int i = 0; i < 64; ++i)
        {
            if (note)
                instrument->strike();
            r.block (64);
        }
    }
    /** Samples from `from` on that are not what was heard `latency` samples after their place. (Up to
        the close: from there on the loop is heard too.) */
    int differs (int64_t from, int64_t latency) const
    {
        int bad = 0;
        for (int c = 0; c < 2; ++c)
        {
            const auto clip = r.copyClip (0, 0, c);
            for (auto w = from; w < (int64_t) clip.size() - latency; ++w)
            {
                const auto at = (size_t) (r.anchor (0, 0) + w + latency);
                if (at < heard[c].size() && std::abs (clip[(size_t) w] - heard[c][at]) > 1.0e-6f)
                    ++bad;
            }
        }
        return bad;
    }
    float heardStep (size_t from) const
    {
        float step = 0.0f;
        for (const auto& channel : heard)
            for (auto i = std::max<size_t> (from, 1); i < channel.size(); ++i)
                step = std::max (step, std::abs (channel[i] - channel[i - 1]));
        return step;
    }

    Rig r;
    SignalInstrument* instrument = nullptr;
    std::array<std::vector<float>, 2> heard;
};

float loopStep (const Rig& r, int track, int scene)
{
    float step = 0.0f;
    for (int c = 0; c < r.slot (track, scene).channels.load(); ++c)
    {
        const auto clip = r.copyClip (track, scene, c);
        for (size_t i = 0; i < clip.size(); ++i)
            step = std::max (step, std::abs (clip[i] - clip[(i + clip.size() - 1) % clip.size()]));
    }
    return step;
}
float peak (const std::vector<float>& x, size_t from, size_t to)
{
    float p = 0.0f;
    for (auto i = from; i < std::min (to, x.size()); ++i)
        p = std::max (p, std::abs (x[i]));
    return p;
}
} // namespace

//==============================================================================
class WetTakeTest : public juce::UnitTest
{
public:
    WetTakeTest() : juce::UnitTest ("WetTake", "LoopMind") {}

    void runTest() override
    {
        for (const int live : { 0, 1, 2 })
        {
            static const char* const names[] { "off", "on", "switched during the take" };
            beginTest (juce::String ("a take is the sound that was heard, monitored or not; Live FX ") + names[live]);
            std::array<std::vector<float>, 2> takes[3];
            for (const int mon : { 0, 1, 2 })   // MON on, off, switched during the take
            {
                Keys k (tone, louder());
                k.plugin (0.5f, 100);
                auto& tp = k.e().trackParams (0);
                tp.liveFx.store (live != 0);
                tp.monitor.store (mon != 1);
                k.r.run (4800);
                k.begin();
                k.r.run (9600);
                k.e().setPlayPan (0, -0.4f);
                k.r.run (4800);
                if (live == 2) tp.liveFx.store (false);
                if (mon == 2) tp.monitor.store (false);
                k.r.run (4800);
                if (live == 2) tp.liveFx.store (true);
                if (mon == 2) tp.monitor.store (true);
                k.r.run (9600);
                k.close();
                expect (k.r.state (0, 0) == ClipState::Playing);
                expectEquals (k.r.slot (0, 0).channels.load(), 2);
                for (int c = 0; c < 2; ++c)
                    takes[mon][(size_t) c] = k.r.copyClip (0, 0, c);
                if (mon == 0)
                {
                    k.r.run (Keys::kOutput * 2);
                    expectEquals (k.differs (2 * k.r.declick(), Keys::kOutput + (live != 0 ? 100 : 0)), 0, "as heard");
                    expectGreaterThan (peak (takes[0][0], 20000, 28000), 1.2f * peak (takes[0][1], 20000, 28000), "with its pan");
                }
                expectEquals (k.r.callbackAllocations, 0LL);
            }
            expect (takes[0] == takes[1], "the same take with MON off");
            expect (takes[0] == takes[2], "the same take with MON switched");
        }

        beginTest ("effects, plugins, another sound and the pan change nothing in a loop that is recorded");
        {
            Keys k (tone, louder());
            k.plugin (0.5f);
            k.e().setPlayPan (0, 0.5f);
            k.r.run (4800);
            k.begin();
            k.r.run (19200);
            k.close();
            k.e().trackParams (0).monitor.store (false);
            k.r.run (k.r.length (0, 0));
            const auto left = k.r.copyClip (0, 0, 0), right = k.r.copyClip (0, 0, 1);
            expect (left != right);
            const auto version = k.r.slot (0, 0).contentVersion.load();
            const auto cycle = [&k]
            {
                const auto length = k.r.length (0, 0);
                k.r.runTo (k.r.anchor (0, 0) + ((k.r.pos() - k.r.anchor (0, 0)) / length + 1) * length);
                const auto from = k.r.pos();
                k.r.runTo (from + length);
                std::array<std::vector<float>, 2> played;
                for (size_t c = 0; c < 2; ++c)
                    played[c].assign (k.heard[c].begin() + from, k.heard[c].begin() + from + length);
                return played;
            };
            const auto before = cycle();
            const auto expectSame = [&] (const char* what)
            {
                k.r.run (9600);
                expect (k.r.copyClip (0, 0, 0) == left && k.r.copyClip (0, 0, 1) == right, what);
                expect (cycle() == before, juce::String (what) + ": it plays the same");
            };
            auto boost = louder()[(size_t) TrackSlot::Eq1];
            boost.values[EqParam::Low] = -12.0f;
            k.chain().updateSlot (TrackSlot::Eq1, boost);
            k.chain().updateSlot (TrackSlot::Delay, echo()[(size_t) TrackSlot::Delay]);
            expectSame ("effects changed");
            k.plugin (3.0f, 50);
            expectSame ("another plugin");
            k.e().setTrackInserts (0, nullptr);
            expectSame ("no plugin");
            k.e().setPlayPan (0, -1.0f);
            expectSame ("panned");
            k.e().trackParams (0).liveFx.store (false);
            expectSame ("its FX off");
            k.e().trackParams (0).liveFx.store (true);
            k.e().setTrackInstrument (0, createInstrument (InstrumentPresets::indexOf ("organ-jazz")));
            expectSame ("another instrument");
            expect (k.r.slot (0, 0).contentVersion.load() == version);
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        beginTest ("a take through a latent plugin and an amp sits where it was played");
        for (const bool amp : { false, true })
        {
            auto strikeAt = std::make_shared<int64_t> (-1);
            auto fx = trackChain();
            if (amp)
                fx[(size_t) TrackSlot::Amp].bypassed = false;
            Keys k ([strikeAt] (int64_t n) { return n == *strikeAt ? 0.5f : 0.0f; }, fx);
            k.plugin (1.0f, 100);
            k.r.run (24000);
            k.begin();
            k.r.run (9600);
            *strikeAt = k.instrument->rendered;
            const auto playedAt = k.r.pos();
            k.r.run (9600);
            k.close();
            const auto clip = k.r.copyClip (0, 0);
            const auto loudest = std::distance (clip.begin(), std::max_element (clip.begin(), clip.end(),
                                     [] (float a, float b) { return std::abs (a) < std::abs (b); }));
            const auto wanted = playedAt - Keys::kOutput - k.r.anchor (0, 0);
            expect (std::abs (clip[(size_t) loudest]) > 0.01f);
            expect (std::abs ((int64_t) loudest - wanted) <= (amp ? 24 : 0),
                    juce::String ((juce::int64) loudest) + ", wanted " + juce::String ((juce::int64) wanted));
        }

        for (const bool overdub : { false, true })
        {
            beginTest (juce::String (overdub ? "an overdub" : "a take") + " through a latent plugin keeps the notes that sound in it, from the first to the last");
            constexpr int kPlugin = 1000, kDevice = 200;
            Rig r (kRate, 20.0, 0, 2);
            ProjectInfo info;
            r.source = [] (int64_t, int) { return 0.0f; };
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.post (Command::Type::SetDeviceLatency, 0, 0, 0, 0.0, kDevice);
            r.post (Command::Type::Select, 0, 0);
            r.engine->setTrackInstrument (0, createInstrument (InstrumentPresets::indexOf ("organ-jazz")));
            r.engine->setTrackInserts (0, std::make_unique<Plugin> (1.0f, kPlugin));
            r.run (4800);
            const auto key = [&r] (int status, int note)
            {
                const uint8_t m[3] { (uint8_t) status, (uint8_t) note, 100 };
                r.engine->pushKeyboardMidi (7, m, 3);
            };
            const auto press = [&]
            {
                if (overdub)
                    r.post (Command::Type::Overdub, 0, 0);
                else
                    r.cycle (0, 0);
                r.block (1);
                return r.pos() - 1;
            };
            if (overdub)
            {
                r.cycle (0, 0);
                r.block (1);
                r.run (96000);
                r.cycle (0, 0);
                r.run (48000 * 4);
                expect (! r.slot (0, 0).capturing.load());
            }
            const auto opened = press();
            r.runTo (opened + kDevice + 64);   // its sound arrives 64 samples into the window
            const auto first = r.pos();
            key (0x90, 60);
            r.run (24000);
            const auto closed = press();
            r.runTo (closed + kDevice + 300);   // this one's when the window has closed
            key (0x90, 67);
            r.run (kPlugin + 4800);
            expect (! r.slot (0, 0).capturing.load(), "a new note was struck: no tail");
            key (0x80, 67);
            key (0x80, 60);
            r.run (9600);
            MidiTakes::service (*r.engine, info);
            const auto clip = MidiTakes::loopClip (*r.engine, info, 0, 0);
            expect (clip != nullptr && clip->notes.size() == 1, "the first note, and not the last");
            if (clip != nullptr && ! clip->notes.empty())
            {
                const auto length = r.length (0, 0);
                expectEquals ((int) clip->notes.front().pitch, 60);
                expectEquals ((juce::int64) clip->notes.front().start, (juce::int64) ((first - kDevice - r.anchor (0, 0)) % length));
            }
            expectEquals (r.callbackAllocations, 0LL);
        }

        for (const bool struck : { false, true })
        {
            beginTest (juce::String ("a take closed late through a latent plugin ")
                       + (struck ? "has no tail when a new note sounds past the loop's end" : "rings on into the loop's start"));
            constexpr int kPlugin = 1000, kDevice = 200;
            constexpr int64_t kLoop = 48000;
            Rig r (kRate, 20.0, 0, 2);
            r.source = [] (int64_t, int) { return 0.0f; };
            r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Free);
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.post (Command::Type::SetDeviceLatency, 0, 0, 0, 0.0, kDevice);
            r.post (Command::Type::Select, 0, 0);
            r.engine->setTrackInstrument (0, createInstrument (InstrumentPresets::indexOf ("organ-jazz")));
            r.engine->setTrackInserts (0, std::make_unique<Plugin> (1.0f, kPlugin));
            const std::vector<float> silence ((size_t) kLoop, 0.0f);
            const float* ptrs[] { silence.data() };
            r.engine->installClip (1, 0, ptrs, 1, kLoop);
            r.run (256);
            r.post (Command::Type::Launch, 1, 0);
            r.run (4800);
            const auto key = [&r] (int note)
            {
                const uint8_t m[3] { 0x90, (uint8_t) note, 100 };
                r.engine->pushKeyboardMidi (7, m, 3);
            };
            const auto from = r.anchor (1, 0) + kLoop;
            r.runTo (from);
            r.cycle (0, 0);
            r.runTo (from + 24000);
            key (60);
            r.runTo (from + kLoop + kDevice + 300);   // heard after the loop's end, though struck before that had arrived
            if (struck)
                key (67);
            r.runTo (from + kLoop + 9600);
            r.cycle (0, 0);
            r.run (kDevice + kPlugin + 4800);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) kLoop);
            expect (r.slot (0, 0).capturing.load() == ! struck);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("a note is kept where its sound is, through latent FX too");
        {
            Rig r (kRate, 20.0, 0, 2);
            ProjectInfo info;
            r.source = [] (int64_t, int) { return 0.0f; };
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.post (Command::Type::SetDeviceLatency, 0, 0, 0, 0.0, 200);
            r.post (Command::Type::Select, 0, 0);
            r.engine->setTrackInstrument (0, createInstrument (InstrumentPresets::indexOf ("organ-jazz")));
            r.engine->setTrackInserts (0, std::make_unique<Plugin> (1.0f, 1000));
            r.run (4800);
            const auto key = [&r] (int status, int note)
            {
                const uint8_t m[3] { (uint8_t) status, (uint8_t) note, 100 };
                r.engine->pushKeyboardMidi (7, m, 3);
            };
            r.cycle (0, 0);
            r.block (1);
            r.run (12032);
            const auto struck = r.pos();
            key (0x90, 60);
            r.run (9600);
            key (0x80, 60);
            r.run (24000);
            r.cycle (0, 0);
            r.run (9600);
            MidiTakes::service (*r.engine, info);
            const auto clip = MidiTakes::loopClip (*r.engine, info, 0, 0);
            expect (clip != nullptr && clip->notes.size() == 1);
            if (clip != nullptr && clip->notes.size() == 1)
            {
                const auto audio = r.copyClip (0, 0);
                const auto start = clip->notes.front().start;
                auto onset = std::max<int64_t> (0, start - 1000);   // (past the organ's own ring over the loop start)
                while (onset < (int64_t) audio.size() && std::abs (audio[(size_t) onset]) < 1.0e-4f)
                    ++onset;
                expectEquals ((juce::int64) start, (juce::int64) (struck - 200 - r.anchor (0, 0)));
                expect (onset >= start && onset <= start + 96,   // (the organ's attack; an uncounted latency is 200 or 1000)
                        "its sound at " + juce::String ((juce::int64) onset) + ", the note at " + juce::String ((juce::int64) start));
            }
            expectEquals (r.callbackAllocations, 0LL);
        }

        for (const bool recording : { false, true })
        {
            beginTest (juce::String ("plugins are added, exchanged and removed under a held note") + (recording ? " that is being recorded" : ""));
            Keys k (tone);
            if (recording)
                k.begin();
            else
            {
                std::vector<float> silence (48000, 0.0f);   // (the transport runs)
                const float* ptrs[] { silence.data() };
                k.e().installClip (1, 0, ptrs, 1, 48000);
                k.r.run (256);
                k.r.post (Command::Type::Launch, 1, 0);
            }
            k.r.run (9600);
            const auto from = k.heard[0].size();
            for (const int change : { 0, 1, 2, 3, 4 })
            {
                if (change == 0) k.plugin (2.0f);
                if (change == 1) k.plugin (1.5f, 300);
                if (change == 2) k.plugin (0.0f);
                if (change == 3) k.plugin (1.0f);
                if (change == 4) k.e().setTrackInserts (0, nullptr);
                k.r.run (4800 + 109 * change);
            }
            k.r.run (4800);
            expectLessThan (k.heardStep (from), 0.02f, "heard");
            if (recording)
            {
                k.close();
                expectLessThan (loopStep (k.r, 0, 0), 0.02f, "recorded");
            }
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        beginTest ("an echo left in the FX when they are switched off is gone when they come back");
        {
            auto on = std::make_shared<bool> (true);
            Keys k ([on] (int64_t n) { return *on ? tone (n) : 0.0f; }, echo());
            k.r.run (24000);
            *on = false;
            k.r.run (64);
            k.e().trackParams (0).liveFx.store (false);
            k.r.run (48000 * 12);   // it has long rung out, unheard
            k.e().trackParams (0).liveFx.store (true);
            k.r.run (64);
            k.begin();
            k.r.run (48000);
            k.close();
            expectLessThan (peak (k.r.copyClip (0, 0), 0, 48000), 1.0e-4f, "nothing old is recorded");
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        for (const bool replaced : { false, true })
        {
            beginTest (juce::String ("a plugin that rings when the device restarts rings out after it, unheard")
                       + (replaced ? ", also in the set that took its place meanwhile" : ""));
            auto on = std::make_shared<bool> (true);
            Keys k ([on] (int64_t n) { return *on ? tone (n) : 0.0f; });
            // (two sets with the same plugin in them, as the rack makes them)
            struct Shares final : FxInserts
            {
                explicit Shares (std::shared_ptr<KeepsItsHistory> p) : plugin (std::move (p)) {}
                void prepare (double sampleRate, int block) override { plugin->prepare (sampleRate, block); }
                int latencySamples() const noexcept override { return 0; }
                void processPoint (int point, float* const* channels, int numChannels, int n) noexcept override
                {
                    plugin->processPoint (point, channels, numChannels, n);
                }
                std::shared_ptr<KeepsItsHistory> plugin;
            };
            auto plugin = std::make_shared<KeepsItsHistory>();
            k.e().setTrackInserts (0, std::make_unique<Shares> (plugin));
            k.r.run (24000);
            *on = false;
            k.r.run (64);
            k.e().trackParams (0).liveFx.store (false);
            k.r.run (4800);
            expectGreaterThan (peak (plugin->lines[0], 0, plugin->lines[0].size()), 0.1f, "it still rings");
            k.e().audioStopped();
            if (replaced)
                k.e().setTrackInserts (0, std::make_unique<Shares> (plugin));
            k.e().prepare (kRate, 256, 2, 2);
            k.r.run (48000 * 20);
            expectLessThan (peak (plugin->lines[0], 0, plugin->lines[0].size()), 1.0e-4f, "it has rung out");
            k.e().trackParams (0).liveFx.store (true);
            k.r.run (64);
            k.begin();
            k.r.run (48000);
            k.close();
            expectLessThan (peak (k.r.copyClip (0, 0), 0, 48000), 1.0e-4f, "nothing old is recorded");
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        beginTest ("an instrument's FX run in Loops, and rest in Multitrack once they have rung out");
        {
            Keys k (tone);
            auto owned = std::make_unique<Plugin> (1.0f);
            auto* live = owned.get();
            k.e().setTrackInserts (0, std::move (owned));
            k.e().trackParams (0).monitor.store (false);
            k.r.run (48000);
            auto calls = live->calls;
            k.r.run (4800);
            expectGreaterThan (live->calls, calls, "settled for the next take, with MON off too");
            k.e().setAppMode (AppMode::Song);
            k.r.run (48000 * 4);
            calls = live->calls;
            k.r.run (48000);
            expectEquals (live->calls, calls);
            k.e().setAppMode (AppMode::Loop);
            k.r.run (4800);
            expectGreaterThan (live->calls, calls);
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        for (const bool on : { true, false })
        {
            beginTest (juce::String ("repeats of a delay go on into the loop's start, silence between them") + (on ? "" : ", also of one switched off before the close"));
            auto playing = std::make_shared<bool> (false);
            Keys k ([playing] (int64_t n) { return *playing ? tone (n) : 0.0f; }, echo());
            k.r.run (4800);
            k.begin();
            k.r.run (48000);
            *playing = true;
            k.r.run (2400);
            *playing = false;
            const auto end = k.r.pos();   // the note, and a repeat of it 300 ms, 600 ms ... later
            if (! on)
                k.chain().updateSlot (TrackSlot::Delay, echo (false)[(size_t) TrackSlot::Delay]);
            k.r.run (2400);
            k.r.cycle (0, 0);
            k.r.block (1);
            const auto closed = k.r.anchor (0, 0) + k.r.length (0, 0);
            k.r.run (48000 * 6);
            expect (! k.r.slot (0, 0).capturing.load());
            const auto clip = k.r.copyClip (0, 0);
            for (const int repeat : { 1, 2, 3 })
            {
                const auto at = (size_t) (end - 1200 + 14400 * repeat - Keys::kOutput - closed);
                expectGreaterThan (peak (clip, at - 400, at + 400), 0.01f, "repeat " + juce::String (repeat));
            }
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        for (const int what : { 0, 1, 2, 3 })
        {
            static const char* const names[] { "the pan", "a knob", "an effect", "the input trim" };
            beginTest (juce::String (names[what]) + " turned while the tail is recorded ends it: the loop keeps the sound it was played with");
            Keys k (tone);
            k.r.run (4800);
            k.begin();
            k.r.run (48000);
            k.r.cycle (0, 0);
            k.r.block (1);
            k.r.run (Keys::kOutput + 9600);
            const auto whole = k.r.copyClip (0, 0, 0);
            if (what == 0) k.e().setPlayPan (0, 1.0f);
            if (what == 1) k.instrument->setMacro (0, k.instrument->getMacro (0) > 0.5f ? 0.1f : 0.9f);
            if (what == 2) k.chain().updateSlot (TrackSlot::Eq1, louder()[(size_t) TrackSlot::Eq1]);
            if (what == 3) k.e().trackParams (0).inputTrim.store (2.0f);
            k.r.run (64);
            expect (! k.r.slot (0, 0).capturing.load(), "it has ended");
            k.r.run (48000);
            const auto clip = k.r.copyClip (0, 0, 0);
            // the start as it was, and nothing of the tail 0.3 s in (the take's own sound: two passes in
            // phase or not, so it is compared with the end of the take one second on)
            int bad = 0;
            for (size_t i = 0; i < 4800; ++i)
                bad += Rig::same (clip[i], whole[i]) ? 0 : 1;
            expectEquals (bad, 0, "what the tail had is kept");
            expectWithinAbsoluteError (peak (clip, 14400, 24000), 0.2f, 1.0e-3f, "and nothing more is added");
            expectLessThan (loopStep (k.r, 0, 0), 0.02f);
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        beginTest ("the pan turned between the close and the tail: no tail, the end fades");
        {
            Keys k (tone);
            k.begin();
            k.r.run (48000);
            k.r.cycle (0, 0);
            k.r.block (1);
            k.e().setPlayPan (0, 1.0f);
            k.r.run (48000);
            expectWithinAbsoluteError (peak (k.r.copyClip (0, 0, 0), 4800, 40000), 0.2f, 1.0e-3f);
            expect (! k.r.slot (0, 0).capturing.load());
        }

        beginTest ("a scene that is launched closes the take with the sound it was played with, then brings its own");
        {
            Keys k (tone);
            auto& e = k.e();
            e.setSceneInserts (0, 1, std::make_shared<Plugin> (0.0f, 200));
            auto values = e.sceneValues (0, 1);
            values.pan = 1.0f;
            e.setSceneValues (0, 1, values);
            std::vector<float> silence (48000, 0.0f);
            const float* ptrs[] { silence.data() };
            e.installClip (1, 1, ptrs, 1, 48000);
            k.r.run (4800);
            k.begin();
            k.r.run (48000);
            const auto from = k.heard[0].size();
            k.r.post (Command::Type::LaunchScene, 0, 1);
            k.r.block (1);
            expectEquals (e.transport().activeScene.load(), 1);
            expectWithinAbsoluteError (e.playPan (0, 1), 1.0f, 1.0e-6f, "shown at once");
            k.r.run (48000 * 2);
            expect (! k.r.slot (0, 0).capturing.load());
            const auto length = (size_t) k.r.length (0, 0);
            expectGreaterThan ((int) length, 47000);
            for (int c = 0; c < 2; ++c)
            {
                const auto clip = k.r.copyClip (0, 0, c);
                expectGreaterThan (peak (clip, length - 440, length), 0.19f, "its last 10 ms, channel " + juce::String (c));
            }
            expectLessThan (loopStep (k.r, 0, 0), 0.02f);
            expectLessThan (peak (k.heard[0], from + 24000, k.heard[0].size()), 1.0e-5f, "the scene's own plugin");
            expectEquals (e.trackParams (0).playPan.load(), 1.0f);
            expectWithinAbsoluteError (e.playPan (0, 0), 0.0f, 1.0e-6f);
            expectLessThan (k.heardStep (from), 0.02f, "heard");
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        for (const bool amp : { false, true })
        {
            beginTest (juce::String ("the instrument of a launched scene starts at its own pan, the one it replaces fades out at its own")
                       + (amp ? ", through FX too" : ""));
            for (const bool take : { false, true })
            {
                Keys k (tone, amp ? louder() : trackChain());
                auto& e = k.e();
                const auto fresh = [] (int64_t n) { return 0.2f * (float) std::sin (juce::MathConstants<double>::twoPi * 440.0 * (double) n / kRate); };
                e.setSceneInstrument (0, 1, std::make_shared<SignalInstrument> (fresh));
                auto values = e.sceneValues (0, 1);
                values.pan = 1.0f;
                e.setSceneValues (0, 1, values);
                e.setPlayPan (0, -1.0f);
                std::vector<float> silence (48000, 0.0f);
                const float* ptrs[] { silence.data() };
                if (! take)   // (a take is the scene's first loop: it starts at the press)
                    e.installClip (1, 1, ptrs, 1, 48000);
                k.r.run (4800);
                k.r.post (Command::Type::TransportPlay);
                k.r.run (9600);
                const auto from = k.heard[0].size();
                expectGreaterThan (peak (k.heard[0], from - 960, from), 0.19f);
                expectLessThan (peak (k.heard[1], from - 960, from), 1.0e-5f);
                if (take)
                {
                    k.begin (1);
                    k.r.run (19200);
                    k.close (1);
                    expect (k.r.state (0, 1) == ClipState::Playing && k.r.length (0, 1) > 19000);
                    expectLessThan (peak (k.r.copyClip (0, 1, 0), 0, 19200), 1.0e-3f, "the take has nothing on the left");
                    expectGreaterThan (peak (k.r.copyClip (0, 1, 1), 0, 480), 0.15f, "and its start on the right");
                }
                else
                {
                    k.r.post (Command::Type::LaunchScene, 0, 1);
                    k.r.block (1);
                    expectEquals (e.transport().activeScene.load(), 1);
                    k.r.run (9600);
                    const auto fade = (size_t) std::lround (Engine::kInstrumentFadeSeconds * kRate);
                    expectLessThan (peak (k.heard[0], from + fade + 1, k.heard[0].size()), 1.0e-5f, "nothing more on the left");
                    expectGreaterThan (peak (k.heard[0], from + 240, from + fade), 0.02f, "where the old one fades out");
                    expectLessThan (k.heardStep (from), amp ? 0.06f : 0.02f, "on no step");
                    if (! amp)
                    {
                        float most = 0.0f;
                        for (size_t i = 0; i < 960; ++i)
                            most = std::max (most, std::abs (k.heard[1][from + i] - fresh ((int64_t) i)));
                        expectLessThan (most, 1.0e-4f, "its first sample is as loud as the rest");
                    }
                }
                expectEquals (k.r.callbackAllocations, 0LL);
            }
        }

        beginTest ("a short mono loop that was halved gets its second channel too");
        {
            Rig r (kRate, 20.0, 0, 2);
            r.source = [] (int64_t, int) { return 0.0f; };
            std::vector<float> data (9600);
            for (size_t i = 0; i < data.size(); ++i)
                data[i] = tone ((int64_t) i);
            const float* ptrs[] { data.data() };
            r.engine->installClip (0, 0, ptrs, 1, 9600);
            r.run (256);
            r.post (Command::Type::Halve, 0, 0);
            r.run (4800);
            expectEquals (r.slot (0, 0).channels.load(), 1);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) 4800);
            expectGreaterThan ((juce::int64) r.slot (0, 0).audio.load()->capacity, (juce::int64) 4800, "a buffer too small to be worth compacting");
            const auto mono = r.copyClip (0, 0);
            r.engine->setTrackInstrument (0, std::make_unique<SignalInstrument> (0.0f));
            r.run (4800);
            expectEquals (r.slot (0, 0).channels.load(), 2);
            expect (r.copyClip (0, 0, 0) == mono && r.copyClip (0, 0, 1) == mono);
            expectEquals (r.callbackAllocations, 0LL);
        }

        for (const bool converted : { false, true })
        {
            beginTest (juce::String ("an overdub on a mono loop ") + (converted ? "that was an audio track's" : "that is imported") + " keeps its pan");
            Keys k (tone);
            std::vector<float> mono (48000);
            for (size_t i = 0; i < mono.size(); ++i)
                mono[i] = 0.1f * (float) i / 48000.0f;
            const float* ptrs[] { mono.data() };
            if (converted)
            {
                // the loop is there first; then the track gets its instrument
                k.e().installClip (1, 0, ptrs, 1, 48000);
                k.r.run (256);
                expectEquals (k.r.slot (1, 0).channels.load(), 1);
            }
            else
                k.e().installClip (0, 0, ptrs, 1, 48000);
            const int t = converted ? 1 : 0;
            const auto version = k.r.slot (t, 0).contentVersion.load();
            if (converted)
            {
                k.e().setTrackInstrument (1, std::make_unique<SignalInstrument> (0.25f));
                k.e().trackParams (1).monitor.store (false);
            }
            k.r.run (4800);
            expectEquals (k.r.slot (t, 0).channels.load(), 2);
            if (converted)
                expect (k.r.slot (t, 0).contentVersion.load() == version && ! k.r.slot (t, 0).canUndo.load(), "it is the same loop");
            expect (k.r.copyClip (t, 0, 0) == mono && k.r.copyClip (t, 0, 1) == mono);
            k.e().setPlayPan (t, 1.0f);
            k.r.post (Command::Type::Launch, t, 0);
            k.r.run (24000);   // (the pan has arrived)
            k.r.post (Command::Type::Overdub, t, 0);
            k.r.run (24000);
            k.r.post (Command::Type::Overdub, t, 0);
            k.r.run (48000 * 2);
            const auto left = k.r.copyClip (t, 0, 0), right = k.r.copyClip (t, 0, 1);
            float most = 0.0f, added = 0.0f;
            for (size_t i = 0; i < mono.size(); ++i)
            {
                most = std::max (most, std::abs (left[i] - mono[i]));
                added = std::max (added, std::abs (right[i] - mono[i]));
            }
            expectLessThan (most, 1.0e-6f, "nothing on the left");
            expectGreaterThan (added, 0.19f, "the overdub on the right");
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        for (const int what : { 0, 1, 2 })
        {
            static const char* const names[] { "an overdub that can be undone", "an undone overdub", "a loop-region edit that can be undone" };
            beginTest (juce::String ("a mono loop with ") + names[what] + " gets its second channel too, and keeps its undo");
            Keys k (tone);
            auto& e = k.e();
            std::vector<float> mono (48000);
            for (size_t i = 0; i < mono.size(); ++i)
                mono[i] = 0.1f * (float) i / 48000.0f;
            const float* ptrs[] { mono.data() };
            e.installClip (1, 0, ptrs, 1, 48000);
            k.r.run (256);
            k.r.post (Command::Type::Launch, 1, 0);
            k.r.run (4800);
            if (what == 2)
            {
                LoopRegionSession session;
                juce::String error;
                expect (session.begin (e, 1, 0, error), error);
                LoopRegionEdit edit;
                edit.slip = 1000;
                expect (session.apply (e, edit, error), error);
                k.r.run (4800);
            }
            else
            {
                k.r.source = [] (int64_t, int) { return 0.05f; };
                k.r.post (Command::Type::Overdub, 1, 0);
                k.r.run (24000);
                k.r.post (Command::Type::Overdub, 1, 0);
                k.r.run (9600);
                k.r.source = [] (int64_t, int) { return 0.0f; };
            }
            const auto edited = k.r.copyClip (1, 0);
            expect (edited != mono);
            if (what == 1)
            {
                k.r.post (Command::Type::Undo, 1, 0);
                k.r.run (9600);
                expect (k.r.copyClip (1, 0) == mono);
            }
            expectEquals (k.r.slot (1, 0).channels.load(), 1);
            const auto version = k.r.slot (1, 0).contentVersion.load();
            e.setTrackInstrument (1, std::make_unique<SignalInstrument> (0.25f));
            e.trackParams (1).monitor.store (false);
            k.r.run (9600);

            const auto both = [&] (const std::vector<float>& wanted, const char* why)
            {
                expectEquals (k.r.slot (1, 0).channels.load(), 2, why);
                expect (k.r.copyClip (1, 0, 0) == wanted && k.r.copyClip (1, 0, 1) == wanted, why);
            };
            both (what == 1 ? mono : edited, "the same audio");
            expect (k.r.slot (1, 0).contentVersion.load() == version, "it is the same loop");
            expect (k.r.slot (1, 0).canUndo.load() == (what != 1) && k.r.slot (1, 0).canRedo.load() == (what == 1));
            for (const bool back : { what != 1, what == 1 })
            {
                k.r.post (back ? Command::Type::Undo : Command::Type::Redo, 1, 0);
                k.r.run (9600);
                both (back ? mono : edited, back ? "undone" : "redone");
            }

            const auto before = k.r.copyClip (1, 0);
            e.setPlayPan (1, 1.0f);
            k.r.run (24000);   // (the pan has arrived)
            k.r.post (Command::Type::Overdub, 1, 0);
            k.r.run (24000);
            k.r.post (Command::Type::Overdub, 1, 0);
            k.r.run (48000 * 2);
            const auto left = k.r.copyClip (1, 0, 0), right = k.r.copyClip (1, 0, 1);
            float most = 0.0f, added = 0.0f;
            for (size_t i = 0; i < before.size(); ++i)
            {
                most = std::max (most, std::abs (left[i] - before[i]));
                added = std::max (added, std::abs (right[i] - before[i]));
            }
            expectLessThan (most, 1.0e-6f, "nothing on the left");
            expectGreaterThan (added, 0.19f, "the overdub on the right");
            expectEquals (k.r.callbackAllocations, 0LL);
        }

        beginTest ("the keys' sound reaches a new track with its effects, plugins and pan in place");
        {
            Rig r (kRate, 20.0, 0, 2);
            ProjectInfo info;
            r.block (64);
            InstrumentTracks::chooseSlot (*r.engine, info, 1, InstrumentPresets::indexOf ("ladder-lead"));
            info.trackFx[1] = echo();
            info.applyFxStack (*r.engine, MixerStripKind::Track, 1);
            r.engine->setPlayPan (1, -0.5f);
            r.block (64);
            const auto saved = ProjectIO::pluginHooks();
            int copies = 0;
            ProjectIO::pluginHooks().copyScene = [&] (int, int, int t, int s)
            {
                ++copies;
                expect (r.engine->getSceneInstrument (t, s) == nullptr, "the plugins are there before the instrument");
                expect (r.engine->hasTrackChain (t));
            };
            SceneStates::giveKeysInstrument (*r.engine, info, 0, 0, 1);
            ProjectIO::pluginHooks() = saved;
            expectEquals (copies, 1);
            expect (r.engine->getTrackInstrument (0) != nullptr);
            const auto playing = [&] (int t) { return ProjectIO::withLiveSettings (info.trackFx[(size_t) t], r.engine->getTrackChain (t)); };
            expect (playing (0) == playing (1), "its effects");
            expect (info.trackFx[0] == info.trackFx[1]);
            expectWithinAbsoluteError (r.engine->playPan (0, 0), -0.5f, 1.0e-6f);
        }
    }
};

static WetTakeTest wetTakeTest;
