// The input chain ("Input FX") under a sustained sound: whatever changes in it while a note
// rings (a preset, a switch, a plugin, the pedal, the trim, the input socket) the sound that is
// monitored and the loop that is being recorded through it never jump (a click or pop).
//
// The input is a steady sine. Each change is made at several points of its cycle (a cut that
// happens to fall on a zero crossing is silent), while a take records. The largest
// sample-to-sample step during the change is held against the steepest the sound is before
// and after it: a fade between two sounds is at most as steep as the two together, a cut
// steps by the level itself.

#include "TestRig.h"
#include "engine/MixerFx.h"
#include "midi/MidiMapping.h"
#include "plugins/HostedPlugin.h"
#include "plugins/PluginInsertSet.h"

#include <juce_core/juce_core.h>
#include <algorithm>
#include <cmath>
#include <functional>

namespace
{
using namespace lmtest;

constexpr float kAmplitude = 0.15f;
constexpr double kHz = 110.0;
constexpr int kPedalCc = 11, kToeCc = 12;

/** A plugin with a gain and a real delay of `latency` samples (reported). */
class GainPlugin final : public juce::AudioPluginInstance
{
public:
    GainPlugin (float g, int delay)
        : juce::AudioPluginInstance (BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                                      .withOutput ("Out", juce::AudioChannelSet::stereo())),
          gain (g), latency (delay) {}

    const juce::String getName() const override { return "Gain"; }
    void fillInPluginDescription (juce::PluginDescription& d) const override { d.name = "Gain"; }
    void prepareToPlay (double, int) override
    {
        ring.assign (2, std::vector<float> ((size_t) latency + 1, 0.0f));
        writePos = 0;
        setLatencySamples (latency);
    }
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        const auto n = buffer.getNumSamples();
        const auto size = latency + 1;
        for (int c = 0; c < std::min (2, buffer.getNumChannels()); ++c)
        {
            auto* data = buffer.getWritePointer (c);
            auto& line = ring[(size_t) c];
            auto w = writePos;
            for (int i = 0; i < n; ++i)
            {
                line[(size_t) w] = data[i];
                auto r = w - latency;
                if (r < 0) r += size;
                data[i] = line[(size_t) r] * gain;
                if (++w == size) w = 0;
            }
        }
        writePos = (writePos + n) % size;
    }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

private:
    float gain;
    int latency;
    std::vector<std::vector<float>> ring;
    int writePos = 0;
};

std::shared_ptr<HostedPlugin> plugin (float gain, int latency = 0)
{
    return std::make_shared<HostedPlugin> (std::make_unique<GainPlugin> (gain, latency), std::make_shared<PluginSlotControl>(), false);
}

std::unique_ptr<FxInserts> inserts (std::vector<std::shared_ptr<HostedPlugin>> plugins, InsertPoint point = InsertPoint::End)
{
    std::vector<PluginInsertSet::Entry> entries;
    for (size_t i = 0; i < plugins.size(); ++i)
        entries.push_back ({ plugins[i], point, (int) i });
    return std::make_unique<PluginInsertSet> (std::move (entries));
}

FxStackConfig chainWith (std::initializer_list<int> on)
{
    auto chain = trackChain();
    for (const auto slot : on)
        chain[(size_t) slot].bypassed = false;
    return chain;
}
/** Delay, chorus and reverb: every tail a swap could cut. */
FxStackConfig ambient() { return chainWith ({ TrackSlot::Chorus, TrackSlot::Delay, TrackSlot::Reverb }); }
/** Drive into the amp and its cabinet, in a room: a different level, tone and latency. */
FxStackConfig crunch() { return chainWith ({ TrackSlot::Drive1, TrackSlot::Amp, TrackSlot::Cab, TrackSlot::Room }); }
FxStackConfig allOff() { return trackChain(); }
/** A stack of another layout (as a 4.x project has them). */
FxStackConfig legacy()
{
    auto delay = defaultFxSlot (FxType::Delay);
    auto gain = defaultFxSlot (FxType::Gain);
    return { gain, delay };
}

struct FxRig
{
    explicit FxRig (double rate = 48000.0) : r (rate, 20.0, 0, 2)
    {
        r.source = [rate] (int64_t clock, int channel)
        {
            // the second socket carries another instrument: a move between them is heard
            const auto hz = channel == 0 ? kHz : 164.8;
            return kAmplitude * (float) std::sin (juce::MathConstants<double>::twoPi * hz * (double) clock / rate);
        };
        r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
        r.post (Command::Type::SetCountIn, 0, 0, 0);
        r.post (Command::Type::SetMetronome, 0, 0, 0);
        r.post (Command::Type::Select, 0, 0);
        r.engine->trackParams (0).monitor.store (true);
        r.engine->trackParams (1).monitor.store (false);
        r.engine->trackParams (1).inputChannel.store (1);   // track 2 is not on the board input
        r.engine->mapping().bind (Target::continuous (Continuous::LivePedal), { MidiBinding::Type::CC, 1, kPedalCc });
        r.engine->mapping().bind (Target::action (Action::TogglePedalMode), { MidiBinding::Type::CC, 1, kToeCc, TriggerMode::Press });
        r.block (64);
    }

    void run (int64_t samples)
    {
        for (int64_t done = 0; done < samples;)
        {
            const auto n = (int) std::min<int64_t> (blockSize, samples - done);
            r.block (n);
            for (int c = 0; c < 2; ++c)
                out[c].insert (out[c].end(), r.out[(size_t) c].begin(), r.out[(size_t) c].begin() + n);
            done += n;
        }
    }
    void cc (int number, int value)
    {
        const uint8_t message[3] { 0xB0, (uint8_t) number, (uint8_t) value };
        r.engine->pushMidi (message, 3);
    }
    size_t mark() const { return out[0].size(); }
    MixerFxStack* stack() const { return dynamic_cast<MixerFxStack*> (r.engine->getInputChain()); }

    float maxStep (size_t from, size_t to) const
    {
        float step = 0.0f;
        for (const auto& channel : out)
            for (size_t i = std::max<size_t> (from, 1); i < std::min (to, channel.size()); ++i)
                step = std::max (step, std::abs (channel[i] - channel[i - 1]));
        return step;
    }
    float peak (size_t from, size_t to) const
    {
        float p = 0.0f;
        for (const auto& channel : out)
            for (size_t i = from; i < std::min (to, channel.size()); ++i)
                p = std::max (p, std::abs (channel[i]));
        return p;
    }
    bool finite() const
    {
        for (const auto& channel : out)
            for (const auto v : channel)
                if (! std::isfinite (v))
                    return false;
        return true;
    }

    Rig r;
    std::array<std::vector<float>, 2> out;
    int blockSize = 64;
};

/** The largest step of a recorded loop, its seam included, and the largest between `from` and `to`. */
float clipMaxStep (const Rig& r, int track, int scene, int64_t from = 0, int64_t to = -1)
{
    float step = 0.0f;
    const auto channels = r.slot (track, scene).channels.load();
    for (int ch = 0; ch < channels; ++ch)
    {
        const auto clip = r.copyClip (track, scene, ch);
        const auto end = to < 0 ? (int64_t) clip.size() : std::min<int64_t> (to, (int64_t) clip.size());
        if (from == 0 && to < 0 && ! clip.empty())
            step = std::max (step, std::abs (clip.front() - clip.back()));
        for (auto i = std::max<int64_t> (from, 1); i < end; ++i)
            step = std::max (step, std::abs (clip[(size_t) i] - clip[(size_t) (i - 1)]));
    }
    return step;
}

struct Change
{
    juce::String name;
    std::function<void (FxRig&)> before;   // the sound the note is played into (settles before the take)
    std::function<void (FxRig&)> change;   // what happens while it rings
    float steeper = 0.0f;                  // what the change itself may add to the sound's steepest step
};
} // namespace

//==============================================================================
class InputFxClicksTest : public juce::UnitTest
{
public:
    InputFxClicksTest() : juce::UnitTest ("InputFxClicks", "Engine") {}

    void check (const Change& c, double rate = 48000.0, int blockSize = 64)
    {
        beginTest (c.name + (rate != 48000.0 ? " at " + juce::String (rate) + " Hz" : juce::String())
                   + (blockSize != 64 ? ", blocks of " + juce::String (blockSize) : juce::String()));
        const auto second = (int64_t) rate;
        float worstHeard = 0.0f, worstTaken = -1.0f, bound = 0.0f, loudest = 0.0f;
        long long allocations = 0;
        bool finite = true;
        for (const int offset : { 0, 61, 122, 183, 244, 305, 366 })   // around the sine's 436-sample cycle
        {
            FxRig f (rate);
            f.blockSize = blockSize;
            if (c.before)
                c.before (f);
            f.run (second);                    // the chain's tails have built up
            f.r.cycle (0, 0);                  // a take through all of it
            f.run (1);
            f.run (second / 2 + offset);
            const auto steadyBefore = f.maxStep (f.mark() - (size_t) second / 2, f.mark());
            const auto at = f.mark();
            const auto clipAt = f.r.pos();
            c.change (f);
            f.run (second);
            const auto changed = f.mark();
            f.run (second / 2);
            const auto steadyAfter = f.maxStep (changed, f.mark());
            f.r.cycle (0, 0);
            f.run (1);
            f.run (second / 4);
            f.r.post (Command::Type::StopAll);
            f.run (second / 4);
            expect (f.r.state (0, 0) == ClipState::Stopped && ! f.r.slot (0, 0).capturing.load());

            // Two sounds crossfading are at most as steep as both together; the margin is a
            // 5 ms fade of the full level (0.15 / 240) several times over.
            const auto limit = steadyBefore + steadyAfter + 0.004f + c.steeper;
            const auto heard = f.maxStep (at, changed);
            const auto taken = clipMaxStep (f.r, 0, 0);
            if (heard - limit > worstHeard - bound || bound == 0.0f)
            {
                worstHeard = heard;
                bound = limit;
            }
            worstTaken = std::max (worstTaken, taken - limit);
            loudest = std::max (loudest, f.peak (at, changed));
            allocations += f.r.callbackAllocations;
            finite = finite && f.finite();
            juce::ignoreUnused (clipAt);
        }
        expectLessThan (worstHeard, bound, "heard: a step of " + juce::String (worstHeard, 5) + " where the sound itself steps by " + juce::String (bound, 5));
        expectLessThan (worstTaken, 0.0f, "recorded: the loop steps " + juce::String (worstTaken, 5) + " more than the sound itself");
        expectGreaterThan (loudest, 0.03f, "(the note is heard through it)");
        expect (finite);
        expectEquals (allocations, 0LL);
    }

    void runTest() override
    {
        const auto setChain = [] (FxStackConfig config)
        {
            return [config] (FxRig& f) { f.r.engine->setInputChain (std::make_unique<MixerFxStack> (config)); };
        };
        const auto recall = [] (FxStackConfig config)
        {
            return [config] (FxRig& f) { f.stack()->updateConfig (config); };
        };

        std::vector<Change> changes;
        // ---- presets
        changes.push_back ({ "a preset recalled in place: ambient to crunch", setChain (ambient()), recall (crunch()) });
        changes.push_back ({ "a preset recalled in place: crunch to ambient", setChain (crunch()), recall (ambient()) });
        changes.push_back ({ "a preset recalled in place: everything off", setChain (ambient()), recall (allOff()) });
        changes.push_back ({ "a preset recalled in place: everything on from dry", setChain (allOff()), recall (crunch()) });
        changes.push_back ({ "the chain replaced by another one: ambient to crunch", setChain (ambient()), setChain (crunch()) });
        changes.push_back ({ "the chain replaced by another one: crunch to ambient", setChain (crunch()), setChain (ambient()) });
        changes.push_back ({ "the chain replaced by a stack of another layout", setChain (ambient()), setChain (legacy()) });
        changes.push_back ({ "a stack of another layout replaced by the chain", setChain (legacy()), setChain (crunch()) });
        changes.push_back ({ "the chain taken away", setChain (ambient()), [] (FxRig& f) { f.r.engine->setInputChain (nullptr); } });
        changes.push_back ({ "the crunch chain taken away", setChain (crunch()), [] (FxRig& f) { f.r.engine->setInputChain (nullptr); } });
        changes.push_back ({ "a chain installed on the dry input", {}, setChain (crunch()) });
        // ---- switches
        const auto action = [] (Action a) { return [a] (FxRig& f) { f.r.engine->postAction (a); }; };
        changes.push_back ({ "the board's Delay switch, off (audio thread)", setChain (ambient()), action (Action::ToggleDelay) });
        changes.push_back ({ "the board's Reverb switch, off (audio thread)", setChain (ambient()), action (Action::ToggleReverb) });
        changes.push_back ({ "the board's Chorus switch, off (audio thread)", setChain (ambient()), action (Action::ToggleChorus) });
        changes.push_back ({ "the board's Drive switch, on (audio thread)", setChain (ambient()), action (Action::ToggleDrive) });
        changes.push_back ({ "the board's Drive switch, off (audio thread)", setChain (crunch()), action (Action::ToggleDrive) });
        const auto ui = [] (FxType type, bool bypassed, int instance = 0)
        {
            return [type, bypassed, instance] (FxRig& f) { f.stack()->setEffectBypassed (type, bypassed, instance); };
        };
        changes.push_back ({ "the Amp switched on from the screen", setChain (ambient()), ui (FxType::Amp, false) });
        changes.push_back ({ "the Amp switched off from the screen", setChain (crunch()), ui (FxType::Amp, true) });
        changes.push_back ({ "the Cab switched off from the screen", setChain (crunch()), ui (FxType::Cab, true) });
        changes.push_back ({ "the Compressor switched on from the screen", setChain (crunch()), ui (FxType::Compressor, false) });
        changes.push_back ({ "the Phaser switched on from the screen", setChain (ambient()), ui (FxType::Phaser, false) });
        changes.push_back ({ "the Tremolo switched on from the screen", setChain (ambient()), ui (FxType::Tremolo, false) });
        changes.push_back ({ "the Whammy switched on from the screen", setChain (ambient()), ui (FxType::Whammy, false) });
        changes.push_back ({ "the Chorus switched on from the screen, after the amp", setChain (crunch()), ui (FxType::Chorus, false) });
        changes.push_back ({ "the Whammy switched on from the screen, after the amp", setChain (crunch()), ui (FxType::Whammy, false) });
        changes.push_back ({ "the Whammy switched on at the toe", setChain (ambient()), [] (FxRig& f) { f.stack()->setEffectParameter (FxType::Whammy, WhammyParam::Pedal, 1.0f); f.stack()->setEffectBypassed (FxType::Whammy, false); } });
        changes.push_back ({ "the Room switched off from the screen", setChain (crunch()), ui (FxType::Room, true) });
        // The delay glides to its new time over 25 ms like a tape: from the default 330 ms to
        // 120 ms the repeats play up to 1 + 210 / 25 = 9.4 times faster while it does, and are
        // that much steeper (their level 0.15 * 2 pi 110 / 48000 a sample at most): no jump.
        changes.push_back ({ "a delay time set while it repeats", setChain (ambient()),
                             [] (FxRig& f) { f.stack()->setEffectParameter (FxType::Delay, DelayParam::Time, 120.0f); },
                             kAmplitude * (float) (juce::MathConstants<double>::twoPi * kHz / 48000.0) * 9.4f });

        for (const auto& c : changes)
            check (c);
        check ({ "a preset recalled in place: crunch to ambient", setChain (crunch()), recall (ambient()) }, 44100.0, 128);
        check ({ "the chain replaced by another one: ambient to crunch", setChain (ambient()), setChain (crunch()) }, 96000.0, 32);
        check ({ "the chain taken away", setChain (ambient()), [] (FxRig& f) { f.r.engine->setInputChain (nullptr); } }, 44100.0, 480);

        // ---- user plugins (kept alive here as the plugin rack keeps them)
        for (const int latency : { 0, 96 })
        {
            const auto with = latency > 0 ? " (a plugin with " + juce::String (latency) + " samples of latency)" : juce::String();
            auto a = plugin (0.5f, latency);
            auto b = plugin (1.6f, 0);
            const auto fresh = [&a, &b, latency]
            {
                a = plugin (0.5f, latency);
                b = plugin (1.6f, 0);
            };
            const auto install = [&] (std::function<std::unique_ptr<FxInserts>()> make, bool chain = true)
            {
                return [&, make, chain] (FxRig& f)
                {
                    fresh();
                    if (chain)
                        f.r.engine->setInputChain (std::make_unique<MixerFxStack> (ambient()));
                    if (make)
                        f.r.engine->setInputInserts (make());
                };
            };
            const auto swap = [&] (std::function<std::unique_ptr<FxInserts>()> make)
            {
                return [make] (FxRig& f) { f.r.engine->setInputInserts (make ? make() : nullptr); };
            };
            const auto onlyA = [&a] { return inserts ({ a }); };
            const auto onlyB = [&b] { return inserts ({ b }); };
            const auto both = [&a, &b] { return inserts ({ a, b }); };
            const auto preAmp = [&a] { return inserts ({ a }, InsertPoint::PreAmp); };

            check ({ "a user plugin bypassed" + with, install (onlyA), [&a] (FxRig&) { a->control().bypassed.store (true); } });
            check ({ "a user plugin bypassed by its board switch" + with, install (onlyA),
                     [] (FxRig& f) { f.r.engine->getInputInserts()->toggleSlot (0); } });
            check ({ "a bypassed user plugin switched on" + with,
                     [&, install] (FxRig& f) { install (onlyA) (f); a->control().bypassed.store (true); },
                     [&a] (FxRig&) { a->control().bypassed.store (false); } });
            check ({ "a user plugin added" + with, install ({}), swap (onlyA) });
            check ({ "a user plugin added with no chain" + with, install ({}, false), swap (onlyA) });
            check ({ "a user plugin removed" + with, install (onlyA), swap ({}) });
            check ({ "a user plugin replaced by another" + with, install (onlyA), swap (onlyB) });
            check ({ "a second user plugin added" + with, install (onlyB), swap (both) });
            check ({ "one of two user plugins removed" + with, install (both), swap (onlyB) });
            check ({ "a user plugin moved to another insert point" + with, install (onlyA), swap (preAmp) });
        }

        // ---- the pedal, the trim, the socket, the tuner
        const auto ambientChain = setChain (ambient());
        check ({ "the VOL pedal jumped to the heel", ambientChain, [] (FxRig& f) { f.cc (kPedalCc, 0); } });
        check ({ "the VOL pedal jumped to the toe", [ambientChain] (FxRig& f) { ambientChain (f); f.cc (kPedalCc, 0); },
                 [] (FxRig& f) { f.cc (kPedalCc, 127); } });
        check ({ "the VOL pedal swept in coarse steps", ambientChain, [] (FxRig& f)
                 {
                     for (const int value : { 96, 64, 32, 0, 40, 80, 127, 10, 127 })
                     {
                         f.cc (kPedalCc, value);
                         f.run (700);
                     }
                 } });
        check ({ "the wah engaged by the toe switch", ambientChain, [] (FxRig& f) { f.cc (kToeCc, 127); f.cc (kToeCc, 0); } });
        check ({ "the wah swept in coarse steps and switched off", [ambientChain] (FxRig& f) { ambientChain (f); f.cc (kToeCc, 127); f.cc (kToeCc, 0); },
                 [] (FxRig& f)
                 {
                     for (const int value : { 0, 127, 20, 100, 64, 127, 0 })
                     {
                         f.cc (kPedalCc, value);
                         f.run (900);
                     }
                     f.cc (kToeCc, 127);
                     f.cc (kToeCc, 0);
                 } });
        check ({ "the input trim turned down", ambientChain, [] (FxRig& f) { f.r.engine->setBoardTrim (0.2f); } });
        check ({ "the input trim turned up", ambientChain, [] (FxRig& f) { f.r.engine->setBoardTrim (2.5f); } });
        check ({ "the input trim turned to nothing with no chain", {}, [] (FxRig& f) { f.r.engine->setBoardTrim (0.0f); } });
        check ({ "the chain moved to another socket", ambientChain, [] (FxRig& f) { f.r.engine->moveBoardInput ({ 1, false }); } });
        check ({ "the chain moved to another socket with no chain", {}, [] (FxRig& f) { f.r.engine->moveBoardInput ({ 1, false }); } });
        check ({ "the chain moved to the stereo pair", ambientChain, [] (FxRig& f) { f.r.engine->moveBoardInput ({ 0, true }); } });
        check ({ "the tuner opened (the monitor mutes, the take goes on)", ambientChain, [] (FxRig& f) { f.r.engine->postAction (Action::ShowTuner); } });
        check ({ "the tuner closed", [ambientChain] (FxRig& f) { ambientChain (f); f.r.engine->postAction (Action::ShowTuner); },
                 [] (FxRig& f) { f.r.engine->postAction (Action::DismissTuner); } });
    }
};

static InputFxClicksTest inputFxClicksTest;
