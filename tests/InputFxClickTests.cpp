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
#include "instruments/Instrument.h"
#include "midi/MidiMapping.h"
#include "model/BoardController.h"
#include "model/InstrumentTracks.h"
#include "model/Project.h"
#include "plugins/HostedPlugin.h"
#include "plugins/PluginInsertSet.h"

#include <juce_core/juce_core.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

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
    bool take = true;                      // a take records through the change (else the note is only monitored)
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
            if (c.take)
            {
                f.r.cycle (0, 0);              // a take through all of it
                f.run (1);
            }
            f.run (second / 2 + offset);
            const auto steadyBefore = f.maxStep (f.mark() - (size_t) second / 2, f.mark());
            const auto at = f.mark();
            const auto clipAt = f.r.pos();
            c.change (f);
            f.run (second);
            const auto changed = f.mark();
            f.run (second / 2);
            const auto steadyAfter = f.maxStep (changed, f.mark());
            if (c.take)
            {
                f.r.cycle (0, 0);
                f.run (1);
                f.run (second / 4);
                f.r.post (Command::Type::StopAll);
                f.run (second / 4);
                expect (f.r.state (0, 0) == ClipState::Stopped && ! f.r.slot (0, 0).capturing.load());
            }

            // Two sounds crossfading are at most as steep as both together; the margin is a
            // 5 ms fade of the full level (0.15 / 240) several times over.
            const auto limit = steadyBefore + steadyAfter + 0.004f + c.steeper;
            const auto heard = f.maxStep (at, changed);
            const auto taken = c.take ? clipMaxStep (f.r, 0, 0) : -1.0f;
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

        // ---- the pedal swept toe - heel - toe while the note rings (VOL mode, then WAH mode)
        const auto sweep = [] (FxRig& f)
        {
            for (int v = 127; v >= 0; v -= 4) { f.cc (kPedalCc, v); f.run (120); }
            for (int v = 0; v <= 127; v += 4) { f.cc (kPedalCc, v); f.run (120); }
            f.cc (kPedalCc, 127);
        };
        changes.push_back ({ "the volume pedal swept heel and back to toe", [setChain] (FxRig& f)
                             {
                                 setChain (ambient()) (f);
                                 f.cc (kPedalCc, 127);
                             }, sweep });
        changes.push_back ({ "the wah swept heel and back to toe", [setChain] (FxRig& f)
                             {
                                 setChain (ambient()) (f);
                                 f.cc (kPedalCc, 127);
                                 f.cc (kToeCc, 127);   // WAH mode: the chain's wah engages
                                 f.cc (kToeCc, 0);
                             }, sweep });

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
        // ---- the app's mode: Multitrack does not monitor the looper's input, Looper does. The
        // monitored sound fades out and in on the switch (with a take running the chain runs on;
        // with none, Multitrack lets it rest once its tails have rung out).
        const auto toMode = [] (AppMode m) { return [m] (FxRig& f) { f.r.engine->setAppMode (m); }; };
        const auto inSong = [ambientChain] (FxRig& f) { ambientChain (f); f.r.engine->setAppMode (AppMode::Song); };
        for (const bool take : { true, false })
        {
            const juce::String how = take ? ", a take running" : ", no take";
            check ({ "Looper switched to Multitrack" + how, ambientChain, toMode (AppMode::Song), 0.0f, take });
            check ({ "Looper switched to Multitrack with no chain" + how, {}, toMode (AppMode::Song), 0.0f, take });
            check ({ "Multitrack switched to Looper" + how, inSong, toMode (AppMode::Loop), 0.0f, take });
            check ({ "Looper switched to Multitrack and back 40 ms later" + how, ambientChain,
                     [] (FxRig& f) { f.r.engine->setAppMode (AppMode::Song); f.run (1920); f.r.engine->setAppMode (AppMode::Loop); }, 0.0f, take });
            check ({ "Multitrack switched to Looper and back 40 ms later" + how, inSong,
                     [] (FxRig& f) { f.r.engine->setAppMode (AppMode::Loop); f.run (1920); f.r.engine->setAppMode (AppMode::Song); }, 0.0f, take });
        }
        check ({ "the tuner closed", [ambientChain] (FxRig& f) { ambientChain (f); f.r.engine->postAction (Action::ShowTuner); },
                 [] (FxRig& f) { f.r.engine->postAction (Action::DismissTuner); } });
    }
};

static InputFxClicksTest inputFxClicksTest;

//==============================================================================
// A plugin with latency switched on and straight off again (a double tap of its foot switch, a
// switch that bounces) before its fade-in is through: what plays is the dry signal, or a fade
// toward the plugin and back, never the plugin at a level above the crossfade (a burst of what
// it held from before it was last switched off, or of its own output at full level).
class PluginSwitchBackTest : public juce::UnitTest
{
public:
    PluginSwitchBackTest() : juce::UnitTest ("PluginSwitchBack", "Engine") {}

    void runTest() override
    {
        constexpr double rate = 48000.0;
        constexpr int block = 16;
        constexpr int fade = 480;   // the 10 ms crossfade
        for (const int latency : { 256, 960, 2048 })
            for (const int gap : { 1, latency / 2, latency - 1, latency + 1, latency + fade / 2, latency + fade - 16 })
            {
                beginTest ("a plugin with " + juce::String (latency) + " samples of latency is switched on and off again "
                           + juce::String (gap) + " samples later");
                auto host = plugin (0.5f, latency);
                host->prepare (rate, 512);   // switched on: it plays from the start

                std::vector<float> left ((size_t) block), right ((size_t) block);
                float* channels[2] { left.data(), right.data() };
                double phase = 0.0;
                float previous = 0.0f, maxStep = 0.0f, steepest = 0.0f;
                int t = 0;
                const auto run = [&] (int samples, bool measure)
                {
                    for (int done = 0; done < samples;)
                    {
                        const auto n = std::min (block, samples - done);
                        for (int i = 0; i < n; ++i)
                        {
                            left[(size_t) i] = right[(size_t) i] = kAmplitude * (float) std::sin (juce::MathConstants<double>::twoPi * phase);
                            phase += kHz / rate;
                            phase -= std::floor (phase);
                        }
                        host->process (channels, 2, n, nullptr);
                        done += n;
                        for (int i = 0; i < n; ++i, ++t)
                        {
                            const auto step = std::abs (left[(size_t) i] - previous);
                            if (measure)
                                maxStep = std::max (maxStep, step);
                            else if (t > latency + fade)
                                steepest = std::max (steepest, step);
                            previous = left[(size_t) i];
                        }
                    }
                };

                run (latency + 4 * fade, false);   // on: it holds the sound
                host->control().bypassed.store (true);
                run (latency + 4 * fade, false);   // off, at rest: it still holds the sound from before
                host->control().bypassed.store (false);
                run (gap, true);
                host->control().bypassed.store (true);
                run (latency + 4 * fade, true);

                expect (steepest > 0.001f, "the sound itself: " + juce::String (steepest));
                expect (maxStep <= steepest * 1.1f,
                        "the largest step " + juce::String (maxStep) + " against " + juce::String (steepest) + " for the sound");
            }
    }
};

static PluginSwitchBackTest pluginSwitchBackTest;

namespace
{
/** One sine while a key is down (5 ms attack, 30 ms release); a restart of the device cuts it. */
class Drone final : public Instrument
{
public:
    Drone() : Instrument (0) {}
    void prepare (double rate, int) override { sr = rate; panic(); }
    int activeVoices() const noexcept override { return held ? 1 : 0; }
    void panic() noexcept override { held = false; env = 0.0f; }

protected:
    void noteOn (int, float) noexcept override { held = true; }
    void noteOff (int) noexcept override { held = false; }
    void sustainChanged (bool) noexcept override {}
    void renderBlock (float* left, float* right, int n) noexcept override
    {
        for (int i = 0; i < n; ++i)
        {
            env = held ? std::min (1.0f, env + (float) (1.0 / (0.005 * sr))) : std::max (0.0f, env - (float) (1.0 / (0.03 * sr)));
            left[i] = right[i] = kAmplitude * env * (float) std::sin (juce::MathConstants<double>::twoPi * phase);
            phase += kHz / sr;
            phase -= std::floor (phase);
        }
    }

private:
    bool held = false;
    float env = 0.0f;
    double phase = 0.0, sr = 48000.0;
};

std::unique_ptr<Instrument> makeHeldNote() { return std::make_unique<Drone>(); }
} // namespace

//==============================================================================
// Latency that changes under a take: the chain's or a plugin's, the device's on a restart with
// another buffer size, the sample rate. A take is placed by the latency it started with.
class LatencyChangesTest : public juce::UnitTest
{
public:
    LatencyChangesTest() : juce::UnitTest ("LatencyChanges", "Engine") {}

    void runTest() override
    {
        constexpr int64_t kLoop = 9600;

        for (const int wait : { 1, 64, 100, 300, 2000 })
        {
            beginTest ("a take started " + juce::String (wait) + " samples after a plugin with latency is added is placed by that latency");
            Rig r (48000.0, 5.0, 0, 1);
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.engine->trackParams (0).monitor.store (false);
            r.run (512);
            auto a = plugin (1.0f, 100);
            r.engine->setInputInserts (inserts ({ a }));
            r.run (wait);
            r.cycle (0, 0);
            r.run (1);
            const auto anchor = r.anchor (0, 0);
            r.runTo (anchor + kLoop);
            r.cycle (0, 0);
            r.run (2000);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) kLoop);
            // (the change itself is a dip of 5 ms out, the plugin's latency and 5 ms in: after it
            // every sample sits where it was played)
            int bad = 0;
            for (int64_t w = 1000; w < kLoop; ++w)
                bad += r.sample (0, 0, w) != r.rampAt (anchor + w) ? 1 : 0;
            expectEquals (bad, 0);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("a plugin's latency changes under a take: what follows is moved by the difference, the next take is exact");
        {
            Rig r (48000.0, 5.0, 0, 2);
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            for (int t = 0; t < 2; ++t)
                r.engine->trackParams (t).monitor.store (false);
            auto a = plugin (1.0f, 100);
            auto b = plugin (1.0f, 30);
            r.engine->setInputInserts (inserts ({ a }));
            r.run (2048);
            r.cycle (0, 0);
            r.run (1);
            const auto anchor = r.anchor (0, 0);
            r.runTo (anchor + kLoop / 2);
            r.engine->setInputInserts (inserts ({ b }));   // 70 samples less latency from here on
            r.runTo (anchor + kLoop);
            r.cycle (0, 0);
            r.run (2000);
            expectEquals (r.engine->boardLatencySamples(), 30);
            int bad = 0;
            for (int64_t w = r.declick(); w < kLoop / 2 - 200; ++w)
                bad += r.sample (0, 0, w) != r.rampAt (anchor + w) ? 1 : 0;
            expectEquals (bad, 0, "before the change: where it was played");
            bad = 0;
            for (int64_t w = kLoop / 2 + 1000; w < kLoop - 100; ++w)
                bad += r.sample (0, 0, w) != r.rampAt (anchor + w + 70) ? 1 : 0;
            expectEquals (bad, 0, "after it: 70 samples early (the take keeps the latency it started with)");

            r.post (Command::Type::Select, 1, 0);
            r.cycle (1, 0);
            r.run (1);
            const auto second = r.anchor (1, 0);
            r.run (kLoop * 2);
            bad = 0;
            // (it joined the scene's loop in phase, 2000 samples in: nothing before the press)
            for (int64_t w = 2000 + 2 * r.declick(); w < kLoop; ++w)
                bad += r.sample (1, 0, w) != r.rampAt (second + w) ? 1 : 0;
            expectEquals (bad, 0, "the next take: where it was played");
            expectEquals (r.callbackAllocations, 0LL);
        }

        // The device stops and starts again (another buffer size): what arrives then does not
        // continue what arrived last. Whatever was being recorded runs over the gap without a jump.
        for (const int lat : { 0, 138 })
            for (const int what : { 0, 1, 2, 3, 4 })
            {
                static const char* const names[] { "a take", "the end of a take, 100 samples after its close", "an overdub's first pass",
                                                   "an overdub's second pass", "an instrument's take, a note held" };
                beginTest (juce::String ("the device restarts with another buffer size under ") + names[what] + "; latency " + juce::String (lat));
                constexpr int64_t kTake = 35111;
                Rig r (48000.0, 20.0, 0, 2);
                int64_t gap = 0;
                r.source = [&gap] (int64_t clock, int)
                {
                    return kAmplitude * (float) std::sin (juce::MathConstants<double>::twoPi * kHz * (double) (clock + gap) / 48000.0);
                };
                r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
                r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
                for (int t = 0; t < 2; ++t)
                    r.engine->trackParams (t).monitor.store (false);
                if (what == 4)
                {
                    r.engine->setTrackInstrument (0, makeHeldNote());
                    r.run (64);
                    const uint8_t on[3] { 0x90, 50, 100 };
                    r.engine->pushKeyboardMidi (7, on, 3);
                }
                r.run (512);
                r.cycle (0, 0);
                r.run (1);
                if (what == 0 || what == 4)
                    r.run (kTake / 2);
                else
                {
                    r.run (kTake - 1);
                    r.cycle (0, 0);
                    r.run (what == 1 ? 100 : 5000);
                    if (what >= 2)
                    {
                        r.post (Command::Type::Overdub, 0, 0);
                        r.run (what == 2 ? kTake / 3 : kTake + kTake / 3);
                    }
                }

                // (as MainComponent::audioDeviceAboutToStart does)
                r.engine->audioStopped();
                r.engine->prepare (48000.0, 128, r.numIn, r.numOut);
                r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2 + 32, 0.0, lat - lat / 2 + 32);
                r.engine->process (nullptr, 0, nullptr, 0, 0, nullptr);
                gap = 12345;   // the sine is somewhere else in its cycle
                r.sizes = { 128 };

                r.run (kTake / 4);
                if (what == 0 || what == 4)
                    r.cycle (0, 0);
                else if (what >= 2)
                    r.post (Command::Type::Overdub, 0, 0);
                r.run (kTake * 2);
                expect (r.state (0, 0) == ClipState::Playing, "playing");
                expect (! r.slot (0, 0).capturing.load(), "settled");
                const auto clip = r.copyClip (0, 0);
                float step = clip.empty() ? 0.0f : std::abs (clip.front() - clip.back());
                for (size_t i = 1; i < clip.size(); ++i)
                    step = std::max (step, std::abs (clip[i] - clip[i - 1]));
                expectLessThan (step, 0.02f, "the loop has no jump where the device restarted");
                expectEquals (r.callbackAllocations, 0LL);
            }

        beginTest ("the device comes up at another sample rate: the loops are converted, new takes fade over 5 ms of the new rate");
        {
            Rig r (44100.0, 20.0, 0, 2);
            bool steady = false;
            r.source = [&steady] (int64_t clock, int)
            {
                return steady ? 0.5f : kAmplitude * (float) std::sin (juce::MathConstants<double>::twoPi * kHz * (double) clock / 44100.0);
            };
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            for (int t = 0; t < 2; ++t)
                r.engine->trackParams (t).monitor.store (false);
            r.run (512);
            r.cycle (0, 0);
            r.run (44100);
            r.cycle (0, 0);
            r.run (5000);
            const auto before = r.length (0, 0);
            expectEquals ((juce::int64) before, (juce::int64) 44100);

            r.engine->audioStopped();
            r.engine->prepare (48000.0, 256, r.numIn, r.numOut);
            r.post (Command::Type::StopAll);
            r.post (Command::Type::SetDeviceLatency, 0, 0, 64, 0.0, 64);
            r.engine->process (nullptr, 0, nullptr, 0, 0, nullptr);
            r.run (2048);
            juce::String error;
            expect (ProjectIO::resampleSession (*r.engine, 44100.0, error), error);
            r.run (2048);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) 48000);
            const auto clip = r.copyClip (0, 0);
            float step = std::abs (clip.front() - clip.back()), peak = 0.0f;
            for (size_t i = 1; i < clip.size(); ++i)
            {
                step = std::max (step, std::abs (clip[i] - clip[i - 1]));
                peak = std::max (peak, std::abs (clip[i]));
            }
            expectLessThan (step, 0.02f, "the converted loop has no jump");
            expectWithinAbsoluteError (peak, kAmplitude, 0.005f);
            // 110 Hz still: a cycle is 48000 / 110 samples long
            int crossings = 0;
            for (size_t i = 1; i < clip.size(); ++i)
                crossings += clip[i - 1] < 0.0f && clip[i] >= 0.0f ? 1 : 0;
            expectWithinAbsoluteError (crossings, 110, 1);

            // a new take at the new rate: a 5 ms fade is 240 samples, placed by the new latency
            steady = true;
            r.run (4096);
            r.post (Command::Type::Select, 1, 0);
            r.cycle (1, 0);
            r.run (1);
            r.run (24000);
            r.cycle (1, 0);       // (it runs on to the scene's length)
            r.run (30000);
            expect (r.state (1, 0) == ClipState::Playing);
            expectEquals ((juce::int64) r.length (1, 0), (juce::int64) 48000);
            const auto take = r.copyClip (1, 0);
            const auto len = (int64_t) take.size();
            int bad = 0;
            for (int64_t w = 0; w < len; ++w)
            {
                // the fade-in, and at the start the fold of what arrived past the end
                const auto in = w < 240 ? (float) (w + 1) / 241.0f : 1.0f;
                const auto fold = w < 240 ? (float) (240 - w) / 241.0f : 0.0f;
                bad += std::abs (take[(size_t) w] - 0.5f * (in + fold)) > 1.0e-6f ? 1 : 0;
            }
            expectEquals (bad, 0);
            expectEquals (r.callbackAllocations, 0LL);
        }
    }
};

static LatencyChangesTest latencyChangesTest;

//==============================================================================
// Multitrack (Song) mode: the looper's input is not heard, so the input chain runs only while a
// looper track on the board input records. A take there starts and ends without a jump, the
// chain's delay does not repeat its start as one, and nothing of the last take's delay or reverb
// is left in the chain to sound in the next.
class SongModeInputFxTest : public juce::UnitTest
{
public:
    SongModeInputFxTest() : juce::UnitTest ("SongModeInputFx", "Engine") {}

    void runTest() override
    {
        for (const int lat : { 0, 138 })
            for (const int idle : { 2000, 48000 * 4 })   // (the chain still rings / has long stopped)
            {
                beginTest ("a take through delay and reverb on a sustained note, " + juce::String (idle) + " samples after the last one; latency "
                           + juce::String (lat));
                FxRig f;
                f.r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
                f.r.engine->setAppMode (AppMode::Song);
                f.r.engine->setInputChain (std::make_unique<MixerFxStack> (ambient()));
                f.run (48000);
                for (const int scene : { 0, 1 })
                {
                    f.r.cycle (0, scene);
                    f.run (1);
                    f.run (48000 + 5000 * scene);
                    f.r.cycle (0, scene);
                    f.run (1);
                    f.run (24000);
                    f.r.post (Command::Type::StopAll);
                    f.run (idle);
                }
                f.run (48000);
                for (const int scene : { 0, 1 })
                {
                    expect (f.r.state (0, scene) == ClipState::Stopped && ! f.r.slot (0, scene).capturing.load(), "at rest");
                    // (what the sound through the chain steps by once it has settled)
                    const auto length = f.r.length (0, scene);
                    const auto settled = clipMaxStep (f.r, 0, scene, length / 2, length);
                    expectGreaterThan (settled, 0.001f, "(the note is in the take)");
                    expectLessThan (clipMaxStep (f.r, 0, scene), settled + 0.004f,
                                    "take " + juce::String (scene + 1) + " has no jump, its start repeated by the delay included");
                }
                expectLessThan (f.maxStep (0, f.mark()), 0.02f, "heard");
                expect (f.finite());
                expectEquals (f.r.callbackAllocations, 0LL);
            }

        for (const int idle : { 2000, 24000, 48000 * 4 })
        {
            beginTest ("nothing of the last take's delay and reverb sounds in the next one, " + juce::String (idle) + " samples later");
            FxRig f;
            bool playing = true;
            f.r.source = [&playing] (int64_t clock, int)
            {
                return playing ? kAmplitude * (float) std::sin (juce::MathConstants<double>::twoPi * kHz * (double) clock / 48000.0) : 0.0f;
            };
            f.r.engine->setAppMode (AppMode::Song);
            f.r.engine->setInputChain (std::make_unique<MixerFxStack> (ambient()));
            f.run (4800);
            f.r.cycle (0, 0);
            f.run (1);
            f.run (48000);
            f.r.cycle (0, 0);
            f.run (1);
            f.run (2400);
            f.r.post (Command::Type::StopAll);
            f.run (2400);
            playing = false;               // the player stops: from here on the input is silent
            f.run (idle);
            // (in Looper mode the chain would have rung out by itself: at least 6 s of silence)
            f.run (48000 * 6);
            f.r.cycle (0, 1);
            f.run (1);
            f.run (48000);
            f.r.cycle (0, 1);
            f.run (1);
            f.run (24000);
            f.r.post (Command::Type::StopAll);
            f.run (24000);
            expect (f.r.state (0, 1) == ClipState::Stopped && ! f.r.slot (0, 1).capturing.load(), "at rest");
            float peak = 0.0f;
            for (int ch = 0; ch < f.r.slot (0, 1).channels.load(); ++ch)
                for (const auto v : f.r.copyClip (0, 1, ch))
                    peak = std::max (peak, std::abs (v));
            expectLessThan (peak, 1.0e-3f, "the take of silence is silent");
            expectEquals (f.r.callbackAllocations, 0LL);
        }
    }
};

static SongModeInputFxTest songModeInputFxTest;

//==============================================================================
// A track's instrument is taken out or put in while the track is heard or recorded: the sound
// that goes fades out, the one that comes fades in, in the monitor and in what is recorded.
class InstrumentChangesTest : public juce::UnitTest
{
public:
    InstrumentChangesTest() : juce::UnitTest ("InstrumentChanges", "LoopMind") {}

    void runTest() override
    {
        for (const bool out : { true, false })
            for (const int what : { 0, 1, 2 })
                for (const int lat : { 0, 138 })
                {
                    static const char* const names[] { "monitored", "recording a take", "overdubbing" };
                    beginTest (juce::String ("an instrument is ") + (out ? "taken out of" : "put into") + " a track that is "
                               + names[what] + "; latency " + juce::String (lat));
                    constexpr int64_t kTake = 35111;
                    Rig r (48000.0, 20.0, 0, 2);
                    r.source = [] (int64_t clock, int)
                    {
                        return kAmplitude * (float) std::sin (juce::MathConstants<double>::twoPi * 1.37 * kHz * (double) clock / 48000.0);
                    };
                    r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
                    r.post (Command::Type::SetDeviceLatency, 0, 0, lat / 2, 0.0, lat - lat / 2);
                    r.engine->trackParams (0).monitor.store (true);
                    r.engine->trackParams (1).monitor.store (false);
                    r.engine->trackParams (0).volume.store (0.7f);
                    std::vector<float> heard;
                    r.onBlock = [&] (int n) { heard.insert (heard.end(), r.out[0].begin(), r.out[0].begin() + n); };
                    const auto key = [&r]
                    {
                        const uint8_t on[3] { 0x90, 50, 100 };
                        r.engine->pushKeyboardMidi (7, on, 3);
                    };
                    if (out)
                    {
                        r.engine->setTrackInstrument (0, makeHeldNote());
                        r.run (64);
                        key();
                    }
                    r.run (4800);
                    if (what >= 1)
                    {
                        r.cycle (0, 0);
                        r.run (1);
                        r.run (what == 1 ? kTake / 2 : kTake - 1);
                    }
                    if (what == 2)
                    {
                        r.cycle (0, 0);
                        r.run (5000);
                        r.post (Command::Type::Overdub, 0, 0);
                        r.run (kTake / 3);
                    }
                    const auto from = heard.size();
                    r.engine->setTrackInstrument (0, out ? nullptr : makeHeldNote());
                    r.run (64);
                    if (! out)
                        key();
                    r.run (kTake / 4);
                    if (what == 1)
                        r.cycle (0, 0);
                    else if (what == 2)
                        r.post (Command::Type::Overdub, 0, 0);
                    r.run (kTake * 2);
                    float step = 0.0f;
                    for (size_t i = std::max<size_t> (from, 1); i < heard.size(); ++i)
                        step = std::max (step, std::abs (heard[i] - heard[i - 1]));
                    expectLessThan (step, 0.02f, "heard");
                    if (what >= 1)
                    {
                        expect (r.state (0, 0) == ClipState::Playing, "playing");
                        expect (! r.slot (0, 0).capturing.load(), "settled");
                        expectLessThan (clipMaxStep (r, 0, 0), 0.02f, "the loop has no jump where the instrument changed");
                    }
                    expectEquals (r.callbackAllocations, 0LL);
                }

        // An instrument track as the app makes one (InstrumentTracks::chooseSlot), its FX set in
        // its panel, a plugin in its rack (live and replay instances, as PluginRack installs them)
        // and a hosted instrument in its slot (PluginRack::choosePluginInstrument): a held note.
        // The rack's hook takes the plugins away as the app's does.
        struct Keys
        {
            Keys (int fxKind, float trim, int track = 0) : r (48000.0, 20.0, 0, 2), saved (ProjectIO::pluginHooks())
            {
                r.source = [] (int64_t clock, int)
                {
                    return kAmplitude * (float) std::sin (juce::MathConstants<double>::twoPi * 1.37 * kHz * (double) clock / 48000.0);
                };
                r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
                r.post (Command::Type::Select, track, 0);
                r.block (64);
                ProjectIO::pluginHooks().load = [this] (MixerStripKind kind, int index, const juce::var& plugins)
                {
                    if (kind == MixerStripKind::Track && plugins.isVoid())
                        r.engine->setTrackInserts (index, nullptr, nullptr);
                };
                InstrumentTracks::chooseSlot (*r.engine, info, track, InstrumentPresets::defaultIndex());
                info.trackFx[(size_t) track] = fxKind == 1 ? ambient() : fxKind == 3 ? trackChain() : boosted();
                info.applyFxStack (*r.engine, MixerStripKind::Track, track);
                if (fxKind == 2)
                    r.engine->setTrackInserts (track, inserts ({ plugin (2.0f) }), inserts ({ plugin (2.0f) }));
                r.engine->setTrackInstrument (track, makeHeldNote());
                auto& tp = r.engine->trackParams (track);
                tp.volume.store (0.7f);
                tp.inputTrim.store (trim);
                for (int t = 0; t < 2; ++t)
                    if (t != track)
                        r.engine->trackParams (t).monitor.store (false);
                r.onBlock = [this] (int n) { heard.insert (heard.end(), r.out[0].begin(), r.out[0].begin() + n); };
                r.run (64);
            }
            ~Keys() { ProjectIO::pluginHooks() = saved; }

            /** EQ 1's low shelf at +12 dB: the note (at its corner) comes out louder. */
            static FxStackConfig boosted()
            {
                auto chain = trackChain();
                chain[(size_t) TrackSlot::Eq1].bypassed = false;
                chain[(size_t) TrackSlot::Eq1].values[EqParam::Low] = 12.0f;
                return chain;
            }
            static const char* fxName (int fxKind)
            {
                static const char* const names[] { "EQ +12 dB low", "delay, chorus, reverb", "EQ +12 dB low and a +6 dB plugin", "every effect off" };
                return names[fxKind];
            }
            void key()
            {
                const uint8_t on[3] { 0x90, 50, 100 };
                r.engine->pushKeyboardMidi (7, on, 3);
            }
            /** A loop of the held note on `track`, playing through the replay rack: one an older version
                recorded without its FX (a take is final now, so it is recorded dry, with Live FX off,
                and put back as such a loop). */
            bool loop (int track, int64_t length)
            {
                auto& liveFx = r.engine->trackParams (track).liveFx;
                const bool live = liveFx.exchange (false);
                r.run (4800);
                r.cycle (track, 0);
                r.run (1);
                r.run (length - 1);
                r.cycle (track, 0);
                r.run (4800);
                r.post (Command::Type::StopTrack, track, 0);   // (the held note rings on into the loop until it stops)
                r.run (4800);
                liveFx.store (live);
                const auto left = r.copyClip (track, 0, 0), right = r.copyClip (track, 0, 1);
                const float* both[] { left.data(), right.data() };
                r.engine->installsDryClips = true;   // the replay rack, as before project format 4
                if (! r.engine->installClip (track, 0, both, 2, (int64_t) left.size()))
                    return false;
                r.run (256);
                r.post (Command::Type::Launch, track, 0);
                r.run (9600);
                ClipSnapshot snapshot;
                return r.state (track, 0) == ClipState::Playing && r.engine->readClip (track, 0, snapshot)
                       && r.engine->replaysTrackFx (track, 0, *snapshot.audio);
            }
            float maxStep (size_t from) const
            {
                float step = 0.0f;
                for (size_t i = std::max<size_t> (from, 1); i < heard.size(); ++i)
                    step = std::max (step, std::abs (heard[i] - heard[i - 1]));
                return step;
            }
            float peak (size_t from, size_t to) const
            {
                float p = 0.0f;
                for (size_t i = from; i < std::min (to, heard.size()); ++i)
                    p = std::max (p, std::abs (heard[i]));
                return p;
            }

            Rig r;
            ProjectInfo info;
            ProjectIO::PluginHooks saved;
            std::vector<float> heard;
        };

        // The instrument is taken out the way the app does it (None in the slot: chooseSlot, which
        // takes its chain and plugins away in the same call; the track removed: -Track) or changed
        // for another one, while its note rings through Live FX and / or its loop plays through
        // the replay rack, at unity and at another input trim: nothing steps. What the chain, the
        // plugins and the rack made of them fades out with the instrument.
        for (const int path : { 0, 1, 2 })
            for (const int fxKind : { 0, 1, 2, 3 })
                for (const int what : { 0, 1, 2 })
                    for (const float trim : { 1.0f, 0.5f })
                        for (const int offset : { 0, 109 })   // around the note's 436-sample cycle
                        {
                            if (path == 1 && what != 0)
                                continue;   // (a track with loops is not removed)
                            static const char* const paths[] { "taken out (None)", "taken out with its track (-Track)", "changed for another" };
                            static const char* const names[] { "its note rings through Live FX", "its loop plays through the replay rack",
                                                               "its note rings through Live FX and its loop through the replay rack" };
                            beginTest (juce::String ("an instrument is ") + paths[path] + " (" + Keys::fxName (fxKind) + ", trim "
                                       + juce::String (trim, 1) + "): " + names[what] + "; at " + juce::String (offset));
                            constexpr int64_t kTake = 35111;
                            const int track = path == 1 ? 1 : 0;
                            Keys k (fxKind, trim, track);
                            std::unique_ptr<BoardController> board;
                            if (path == 1)
                                board = std::make_unique<BoardController> (*k.r.engine, k.info, juce::File());
                            k.r.engine->trackParams (track).monitor.store (what != 1);
                            k.key();
                            k.r.run (4800);
                            if (what >= 1)
                                expect (k.loop (track, kTake), "its loop plays through the replay rack");
                            k.r.run (offset);
                            const auto from = k.heard.size();
                            if (path == 0)
                                expect (InstrumentTracks::chooseSlot (*k.r.engine, k.info, track, InstrumentTracks::kNoInstrument));
                            else if (path == 1)
                            {
                                k.r.post (Command::Type::SetGridSize, track, k.r.engine->transport().numScenes.load());
                                board->trackRemoved (track);
                            }
                            else
                                expect (InstrumentTracks::chooseSlot (*k.r.engine, k.info, track, InstrumentPresets::indexOf ("organ-jazz")));
                            if (path != 2)
                                expect (k.r.engine->getTrackChain (track) == nullptr && k.r.engine->getTrackInserts (track) == nullptr,
                                        "its FX went with it");
                            k.r.run (kTake);
                            expectLessThan (k.maxStep (from), 0.02f, "heard");
                            if (what >= 1)
                                expect (k.r.state (track, 0) == ClipState::Playing, "the loop plays on");
                            expectEquals (k.r.callbackAllocations, 0LL);
                        }

        // An instrument put into a track sounds through its FX from its first sample: here a plugin
        // that mutes it comes with it (as a project or an undo puts a track back: the slot, then
        // its plugins), and nothing dry is heard before it. With Live FX off it is heard dry.
        for (const bool liveFx : { true, false })
        {
            beginTest (juce::String ("an instrument put into a track sounds through its FX from its first sample (Live FX ")
                       + (liveFx ? "on" : "off") + ")");
            Rig r (48000.0, 20.0, 0, 2);
            ProjectInfo info;
            r.source = [] (int64_t, int) { return 0.0f; };
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.post (Command::Type::Select, 0, 0);
            r.engine->trackParams (1).monitor.store (false);
            std::vector<float> heard;
            r.onBlock = [&] (int n) { heard.insert (heard.end(), r.out[0].begin(), r.out[0].begin() + n); };
            r.run (4800);
            expect (r.engine->getTrackInstrument (0) == nullptr && r.engine->getTrackChain (0) == nullptr, "an audio track");
            expect (InstrumentTracks::chooseSlot (*r.engine, info, 0, InstrumentPresets::indexOf ("organ-jazz")));
            r.engine->setTrackInserts (0, inserts ({ plugin (0.0f) }), inserts ({ plugin (0.0f) }));
            r.engine->trackParams (0).liveFx.store (liveFx);
            const uint8_t on[3] { 0x90, 48, 100 };
            r.engine->pushKeyboardMidi (7, on, 3);
            const auto from = heard.size();
            r.run (9600);
            float peak = 0.0f;
            for (auto i = from; i < heard.size(); ++i)
                peak = std::max (peak, std::abs (heard[i]));
            expect (r.engine->getTrackInstrument (0) != nullptr);
            if (liveFx)
                expectLessThan (peak, 1.0e-5f, "nothing dry before its FX");
            else
                expectGreaterThan (peak, 0.01f, "heard dry");
            expectEquals (r.callbackAllocations, 0LL);
        }

        // Live FX and Replay FX switched off and on again while the note rings / the loop plays:
        // what is heard crosses over between the FX and the dry sound, never on a step. The same
        // for the track's MON (the note through Live FX goes silent and comes back): the FX
        // come back without an echo or a chorus that resumes on a step.
        for (const int what : { 0, 1, 2 })
            for (const int fxKind : { 0, 1, 2 })
                for (const int offset : { 0, 109 })
                {
                    static const char* const switches[] { "Live FX", "Replay FX", "MON" };
                    const bool replay = what == 1;
                    beginTest (juce::String (switches[what]) + " is switched off and on (" + Keys::fxName (fxKind)
                               + ") while " + (replay ? "a loop plays through Replay FX" : "a note rings through Live FX")
                               + "; at " + juce::String (offset));
                    Keys k (fxKind, 1.0f);
                    auto& tp = k.r.engine->trackParams (0);
                    tp.monitor.store (! replay);
                    k.key();
                    k.r.run (4800);
                    if (replay)
                        expect (k.loop (0, 35111), "its loop plays through the replay rack");
                    k.r.run (offset);
                    auto& flag = what == 0 ? tp.liveFx : what == 1 ? tp.replayFx : tp.monitor;
                    const auto from = k.heard.size();
                    const auto wet = k.peak (from - 4800, from);
                    flag.store (false);
                    k.r.run (9600);
                    const auto off = k.peak (from + 4800, from + 9600);
                    flag.store (true);
                    k.r.run (24000 + 109);
                    expectLessThan (k.maxStep (from), 0.02f, "heard");
                    if (what == 2)
                        expectLessThan (off, 1.0e-4f, "silent");
                    else if (fxKind != 1)
                        expectGreaterThan (wet, off * 1.5f, "the switch changes the sound");
                    expectEquals (k.r.callbackAllocations, 0LL);
                }

        // Two changes of instrument inside the first one's fade-out (10 ms), each sounding: all
        // of them fade to their end, none is cut by the next.
        for (const bool recording : { false, true })
            for (const int gap : { 40, 150, 400 })
            {
                beginTest ("a track's instrument is changed twice, " + juce::String (gap) + " samples apart, a note held on each"
                           + (recording ? ", while it records a take" : ""));
                constexpr int64_t kTake = 35111;
                Rig r (48000.0, 20.0, 0, 2);
                r.source = [] (int64_t, int) { return 0.0f; };
                r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
                std::vector<float> heard;
                r.onBlock = [&] (int n) { heard.insert (heard.end(), r.out[0].begin(), r.out[0].begin() + n); };
                const auto change = [&r]
                {
                    r.engine->setTrackInstrument (0, makeHeldNote());
                    r.block (1);                    // (the audio thread has it)
                    const uint8_t on[3] { 0x90, 50, 100 };
                    r.engine->pushKeyboardMidi (7, on, 3);
                };
                change();
                r.run (4800);
                if (recording)
                {
                    r.cycle (0, 0);
                    r.run (kTake / 2);
                }
                const auto from = heard.size();
                r.sizes = { 16 };
                change();
                r.run (gap - 1);
                change();
                r.run (kTake / 4);
                if (recording)
                    r.cycle (0, 0);
                r.run (kTake * 2);
                float step = 0.0f;
                for (size_t i = std::max<size_t> (from, 1); i < heard.size(); ++i)
                    step = std::max (step, std::abs (heard[i] - heard[i - 1]));
                expectLessThan (step, 0.02f, "heard");
                if (recording)
                {
                    expect (r.state (0, 0) == ClipState::Playing, "playing");
                    expectLessThan (clipMaxStep (r, 0, 0), 0.02f, "the loop has no jump where the instruments changed");
                }
                expectEquals (r.callbackAllocations, 0LL);
            }

        // The slot set to None (or None and then another preset) lands while the audio thread is
        // between reading the instrument and reading its FX (the test seam makes the message
        // thread's stores there), or between two callbacks; or the instrument is seen gone a
        // callback before its FX are. However the stores fall, the ringing note keeps the FX it
        // was heard through until they have faded: it never steps to the dry sound.
        for (const int when : { 0, 1, 2, 3 })
            for (const int fxKind : { 0, 2 })
                for (const int offset : { 0, 109 })
                {
                    static const char* const whens[] { "None lands between the audio thread's reads of the instrument and of its FX",
                                                       "None and another preset land between those reads",
                                                       "None and another preset land between two callbacks",
                                                       "the instrument is seen gone a callback before its FX" };
                    beginTest (juce::String (whens[when]) + " (" + Keys::fxName (fxKind) + "), its note ringing through Live FX; at "
                               + juce::String (offset));
                    Keys k (fxKind, 1.0f);
                    k.r.sizes = { 16 };   // (the FX fade over several callbacks)
                    k.key();
                    k.r.run (4800 + offset);
                    const auto from = k.heard.size();
                    const auto organ = InstrumentPresets::indexOf ("organ-jazz");
                    const auto choose = [&k, when, organ]
                    {
                        InstrumentTracks::chooseSlot (*k.r.engine, k.info, 0, InstrumentTracks::kNoInstrument);
                        if (when == 1 || when == 2)
                            InstrumentTracks::chooseSlot (*k.r.engine, k.info, 0, organ);
                    };
                    bool fired = false;
                    if (when <= 1)
                    {
                        k.r.engine->betweenInstrumentAndFxSnapshots = [&fired, &choose]
                        {
                            if (std::exchange (fired, true))
                                return;
                            // (the message thread's work: its allocations are not the callback's)
                            const auto guarded = allocguard::isEnabled();
                            allocguard::setEnabled (false);
                            choose();
                            allocguard::setEnabled (guarded);
                        };
                        k.r.block (16);
                        k.r.engine->betweenInstrumentAndFxSnapshots = nullptr;
                        expect (fired, "the stores landed between the reads");
                    }
                    else if (when == 2)
                        choose();
                    else
                    {
                        // chooseSlot's stores one by one: the instrument, a callback, then its FX
                        k.r.engine->setTrackInstrument (0, nullptr);
                        k.r.block (16);
                        k.info.trackFx[0] = trackChain();
                        k.info.applyFxStack (*k.r.engine, MixerStripKind::Track, 0);
                        k.r.engine->setTrackInserts (0, nullptr, nullptr);
                    }
                    if (when == 0 || when == 3)
                        expect (k.r.engine->getTrackChain (0) == nullptr && k.r.engine->getTrackInserts (0) == nullptr,
                                "its FX went with it");
                    k.r.run (35111);
                    expectLessThan (k.maxStep (from), 0.02f, "heard");
                    expectEquals (k.r.callbackAllocations, 0LL);
                }

        // The slot's On switch is off (the instrument silent, its note still held) or ramping on
        // again when the instrument is taken out (None, then another preset) or changed for
        // another at once, while a take records the track: its fade-out starts at the level that
        // was heard. Nothing bursts in what is heard or in what is recorded.
        for (const int path : { 0, 1 })
            for (const bool rampingOn : { false, true })
                for (const int fxKind : { 3, 0 })
                    for (const int offset : { 0, 109 })
                    {
                        beginTest (juce::String ("an instrument whose slot is ") + (rampingOn ? "being switched On" : "Off")
                                   + ", its note held, is " + (path == 0 ? "taken out (None) and another preset put in" : "changed for another")
                                   + " while a take records (" + Keys::fxName (fxKind) + "); at " + juce::String (offset));
                        Keys k (fxKind, 1.0f);
                        k.r.source = [] (int64_t, int) { return 0.0f; };
                        k.key();
                        k.r.run (4800);
                        k.r.cycle (0, 0);
                        k.r.run (1);
                        k.r.run (4800);   // the take records the note
                        InstrumentTracks::setSlotOn (*k.r.engine, 0, false);
                        k.r.run (2400 + offset);
                        const auto silentFrom = k.r.pos() - k.r.anchor (0, 0);
                        const auto heardFrom = k.heard.size();
                        if (rampingOn)
                        {
                            InstrumentTracks::setSlotOn (*k.r.engine, 0, true);
                            k.r.run (100);   // (its ramp is 240 samples)
                        }
                        const auto from = k.heard.size();
                        if (path == 0)
                        {
                            expect (InstrumentTracks::chooseSlot (*k.r.engine, k.info, 0, InstrumentTracks::kNoInstrument));
                            k.r.run (64);
                        }
                        expect (InstrumentTracks::chooseSlot (*k.r.engine, k.info, 0, InstrumentPresets::indexOf ("organ-jazz")));
                        k.r.run (4800);
                        const auto to = k.heard.size();
                        const auto silentTo = k.r.pos() - k.r.anchor (0, 0);
                        k.r.cycle (0, 0);   // the take ends
                        k.r.run (9600);
                        expectLessThan (k.maxStep (heardFrom), 0.02f, "heard");
                        expect (k.r.state (0, 0) == ClipState::Playing, "the take plays");
                        expectLessThan (clipMaxStep (k.r, 0, 0, silentFrom, silentTo), 0.02f, "recorded");
                        if (! rampingOn)
                        {
                            expectLessThan (k.peak (from, to), 1.0e-4f, "nothing bursts in what is heard");
                            float recorded = 0.0f;
                            const auto clip = k.r.copyClip (0, 0, 0);
                            for (auto i = silentFrom; i < silentTo && i < (int64_t) clip.size(); ++i)
                                recorded = std::max (recorded, std::abs (clip[(size_t) i]));
                            expectLessThan (recorded, 1.0e-4f, "nothing bursts in what is recorded");
                        }
                        expectEquals (k.r.callbackAllocations, 0LL);
                    }
    }
};

static InstrumentChangesTest instrumentChangesTest;

//==============================================================================
// The hand-offs between the audio thread and the message thread under a random session:
// takes, overdubs, undo, redo, stops, launches and clears on audio and instrument tracks while
// the message side swaps the input chain, recalls presets in place, changes the plugin set,
// moves the board to another socket, changes a track's instrument and services the engine at
// its own pace. Fixed seeds: a failure names the seed and the last actions.
class HandoffSoakTest : public juce::UnitTest
{
public:
    HandoffSoakTest() : juce::UnitTest ("HandoffSoak", "Engine") {}

    void runTest() override
    {
        struct Session { int seed; int latency; bool tempo; bool latencyFirst = false; };
        std::vector<Session> sessions { { 11, 0, false },   { 23, 138, false },  { 37, 600, false },  { 41, 138, true },
                                        { 59, 0, true },    { 73, 64, false },   { 1070, 194, false }, { 1147, 97, true },
                                        { 2507, 244, false }, { 2793, 61, false }, { 9527, 123, false }, { 10547, 0, false },
                                        { 25529, 111, false }, { 25871, 111, false }, { 34383, 37, false } };
        // Both arguments of plugin() used to draw random numbers. Clang drew the gain
        // first and MSVC drew latency first, producing different actions for the same seed.
        // Keep both sets of sessions reproducible on either platform.
        const auto gainFirstCount = sessions.size();
        for (size_t i = 0; i < gainFirstCount; ++i)
        {
            auto other = sessions[i];
            other.latencyFirst = true;
            sessions.push_back (other);
        }
        for (const auto& session : sessions)
        {
            beginTest ("a random session, seed " + juce::String (session.seed) + ", latency " + juce::String (session.latency)
                       + (session.tempo ? ", Tempo mode" : ", Free mode")
                       + (session.latencyFirst ? ", latency first" : ", gain first"));
            constexpr int kTracks = 4, kScenes = 2;
            Rig r (48000.0, 3.0, 0, kTracks);
            r.autoService = false;
            r.source = [] (int64_t clock, int channel)
            {
                const auto hz = channel == 0 ? kHz : 164.8;
                return kAmplitude * (float) std::sin (juce::MathConstants<double>::twoPi * hz * (double) clock / 48000.0);
            };
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.post (Command::Type::SetCountIn, 0, 0, 0);
            r.post (Command::Type::SetMetronome, 0, 0, 0);
            r.post (Command::Type::SetDeviceLatency, 0, 0, session.latency / 2, 0.0, session.latency - session.latency / 2);
            if (session.tempo)
            {
                r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
                r.post (Command::Type::SetTempo, 0, 0, 0, 133.0);
            }
            r.engine->setSceneSwitch (SceneSwitch::Immediate);
            r.engine->trackParams (0).monitor.store (true);
            r.engine->trackParams (1).monitor.store (false);
            r.engine->trackParams (2).monitor.store (false);
            r.engine->trackParams (2).inputChannel.store (1);   // not on the board input
            r.engine->trackParams (3).monitor.store (true);
            r.engine->setTrackInstrument (3, makeHeldNote());

            for (int i = 0; i < 8; ++i)
            {
                r.block (512);   // (the monitor has settled)
                r.engine->service();
            }

            juce::Random rng (session.seed);
            std::vector<std::shared_ptr<HostedPlugin>> rack;   // (kept alive as the plugin rack keeps them)
            std::array<juce::String, 12> recent;
            int recentAt = 0;
            const auto note = [&] (const juce::String& what) { recent[(size_t) (recentAt++ % (int) recent.size())] = what; };
            const auto lastActions = [&]
            {
                juce::String text = "; the last actions: ";
                for (int k = 0; k < (int) recent.size(); ++k)
                    text << recent[(size_t) ((recentAt + k) % (int) recent.size())] << " | ";
                return text;
            };
            const auto key = [&] (bool down)
            {
                const uint8_t m[3] { (uint8_t) (down ? 0x90 : 0x80), 50, 100 };
                r.engine->pushKeyboardMidi (7, m, 3);
            };

            // A hard edge of one of these sounds steps by up to its level (0.15 and more); the
            // steepest all of them are together when everything plays is far below this. (Many
            // layers on a short loop add up: what the sum may step by grows with its level.)
            constexpr float kJump = 0.1f;
            float last[2] { r.out[0][(size_t) r.lastBlock - 1], r.out[1][(size_t) r.lastBlock - 1] };
            float level[2] {};
            bool finite = true;
            juce::String failure;
            const auto listen = [&] (int step)
            {
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < r.lastBlock; ++i)
                    {
                        const auto v = r.out[(size_t) c][(size_t) i];
                        finite = finite && std::isfinite (v);
                        const auto d = std::abs (v - last[c]);
                        level[c] = std::max (std::abs (v), level[c] * 0.9995f);
                        if (d >= std::max (kJump, 0.1f * level[c]) && failure.isEmpty())
                            failure = "the output steps by " + juce::String (d, 4) + " (" + juce::String (last[c], 4) + " to "
                                      + juce::String (v, 4) + ") after action " + juce::String (step) + ", at "
                                      + juce::String (r.pos() - r.lastBlock + i) + lastActions();
                        last[c] = v;
                    }
            };
            // A loop at rest (nothing is being written to it) holds no jump either, its seam included.
            juce::String loopFailure;
            const auto inspectLoops = [&] (int step)
            {
                if (loopFailure.isNotEmpty())
                    return;
                for (int t = 0; t < kTracks; ++t)
                    for (int s = 0; s < kScenes; ++s)
                    {
                        const auto& slot = r.slot (t, s);
                        const auto state = slot.getState();
                        const auto length = slot.length.load();
                        auto* audio = slot.audio.load();
                        if ((state != ClipState::Playing && state != ClipState::Stopped) || audio == nullptr || length < 2
                             || slot.capturing.load() || slot.wrapPending.load() || slot.undoPending.load())
                            continue;
                        const auto* a = audio->channel (0);
                        float jump = std::abs (a[0] - a[length - 1]);
                        float peak = std::abs (a[0]);
                        int64_t where = 0;
                        for (int64_t i = 1; i < length; ++i)
                        {
                            peak = std::max (peak, std::abs (a[i]));
                            if (const auto d = std::abs (a[i] - a[i - 1]); d > jump)
                            {
                                jump = d;
                                where = i;
                            }
                        }
                        if (jump >= std::max (kJump, 0.25f * peak))
                        {
                            loopFailure = "loop " + juce::String (t) + "/" + juce::String (s) + " holds a step of " + juce::String (jump, 4)
                                          + " at " + juce::String (where) + " of " + juce::String (length) + " (its peak: "
                                          + juce::String (peak, 3) + ") after action " + juce::String (step) + lastActions();
                            return;
                        }
                    }
            };
            const auto run = [&] (int64_t samples, int step)
            {
                static const int sizes[] { 1, 17, 64, 128, 333, 512 };
                while (samples > 0)
                {
                    const auto n = (int) std::min<int64_t> (samples, sizes[rng.nextInt (6)]);
                    r.block (n);
                    listen (step);
                    if (rng.nextInt (4) == 0)
                        r.engine->service();   // (a timer on the message thread, not every callback)
                    samples -= n;
                }
            };

            for (int step = 0; step < 1500; ++step)
            {
                const auto t = rng.nextInt (kTracks);
                const auto s = rng.nextInt (kScenes);
                const auto at = " " + juce::String (t) + "/" + juce::String (s);
                // (Not the subject here: a loop of a few milliseconds. A take is not ended within
                // 50 ms of its start and a loop under 100 ms is not halved: every loop has room
                // for its 5 ms fades, and an overdub goes over it a few times, not hundreds.)
                bool young = false;
                for (int tt = 0; tt < kTracks; ++tt)
                    for (int ss = 0; ss < kScenes; ++ss)
                        young = young || (r.slot (tt, ss).getState() == ClipState::Recording && r.pos() - r.slot (tt, ss).anchor.load() < 2400);
                auto action = rng.nextInt (30);
                if ((young && (action <= 5 || (action >= 11 && action <= 13) || action == 15))
                     || (action == 27 && r.slot (t, s).length.load() < 4800))
                    action = 29;
                switch (action)
                {
                    case 0: case 1: case 2: case 3: case 4: case 5:
                        note ("cycle" + at); r.cycle (t, s); break;
                    case 6: case 7: note ("overdub" + at); r.post (Command::Type::Overdub, t, s); break;
                    case 8: case 9: note ("undo" + at); r.post (Command::Type::Undo, t, s); break;
                    case 10: note ("redo" + at); r.post (Command::Type::Redo, t, s); break;
                    case 11: case 12: note ("stop track" + at); r.post (Command::Type::StopTrack, t, s); break;
                    case 13: note ("launch scene" + at); r.post (Command::Type::LaunchScene, 0, s); break;
                    case 14: if (rng.nextInt (3) == 0) { note ("clear" + at); r.post (Command::Type::Clear, t, s); } break;
                    case 15: if (rng.nextInt (3) == 0) { note ("stop all"); r.post (Command::Type::StopAll); } break;
                    case 16: note ("select" + at); r.post (Command::Type::Select, t, s); break;
                    case 17:
                    {
                        const auto which = rng.nextInt (3);
                        note ("chain swap " + juce::String (which));
                        r.engine->setInputChain (which == 0 ? nullptr : std::make_unique<MixerFxStack> (which == 1 ? ambient() : allOff()));
                        break;
                    }
                    case 18: case 19:
                        if (auto* stack = dynamic_cast<MixerFxStack*> (r.engine->getInputChain()))
                        {
                            note ("preset in place");
                            stack->updateConfig (rng.nextBool() ? ambient() : allOff());
                        }
                        break;
                    case 20: case 21:
                    {
                        const auto count = rng.nextInt (3);
                        note ("plugins " + juce::String (count));
                        std::vector<std::shared_ptr<HostedPlugin>> set;
                        for (int i = 0; i < count; ++i)
                        {
                            if (rack.size() < 6 || rng.nextInt (4) == 0)
                            {
                                const auto drawLatency = [&] { return rng.nextBool() ? 0 : 32 * (1 + rng.nextInt (4)); };
                                const auto latency = session.latencyFirst ? drawLatency() : 0;
                                const auto gain = rng.nextBool() ? 0.7f : 1.2f;
                                rack.push_back (plugin (gain, session.latencyFirst ? latency : drawLatency()));
                            }
                            auto next = rack[(size_t) rng.nextInt ((int) rack.size())];
                            if (std::find (set.begin(), set.end(), next) == set.end())
                                set.push_back (next);
                        }
                        const auto end = set.empty() || rng.nextBool();
                        r.engine->setInputInserts (set.empty() ? nullptr : inserts (set, end ? InsertPoint::End : InsertPoint::PreAmp));
                        break;
                    }
                    case 22:
                    {
                        const auto which = rng.nextInt (3);
                        note ("socket " + juce::String (which));
                        r.engine->moveBoardInput (which == 0 ? TrackInput { 0, false } : which == 1 ? TrackInput { 1, false } : TrackInput { 0, true });
                        break;
                    }
                    case 23:
                        if (rng.nextInt (3) == 0)
                        {
                            const auto on = rng.nextBool();
                            note (on ? "instrument in" : "instrument out");
                            r.engine->setTrackInstrument (3, on ? makeHeldNote() : nullptr);
                        }
                        break;
                    case 24: case 25: note ("key down"); key (true); break;
                    case 26: note ("key up"); key (false); break;
                    case 27: if (rng.nextInt (4) == 0) { note ("halve" + at); r.post (Command::Type::Halve, t, s); } break;
                    case 28: note ("service"); r.engine->service(); break;
                    default: break;
                }
                // (often only a few samples apart: the next action lands inside the last one's fades)
                run (rng.nextInt (3) == 0 ? 1 + rng.nextInt (400) : 1 + rng.nextInt (9000), step);
                inspectLoops (step);
            }

            // everything comes to rest
            key (false);
            r.post (Command::Type::StopAll);
            for (int i = 0; i < 400; ++i)
            {
                r.block (512);
                listen (1500);
                r.engine->service();
            }
            inspectLoops (1500);
            expect (failure.isEmpty(), failure);
            expect (loopFailure.isEmpty(), loopFailure);
            expect (finite, "every output sample is finite");
            expectEquals (r.callbackAllocations, 0LL);
            for (int t = 0; t < kTracks; ++t)
                for (int s = 0; s < kScenes; ++s)
                {
                    const auto& slot = r.slot (t, s);
                    const auto where = "slot " + juce::String (t) + "/" + juce::String (s);
                    const auto state = slot.getState();
                    expect (state == ClipState::Empty || state == ClipState::Stopped, where + " is at rest");
                    expect (! slot.capturing.load(), where + " still captures");
                    expect (! slot.wrapPending.load(), where + " still waits for its fold");
                    expect (! slot.undoPending.load(), where + " still waits for an undo");
                    expect (slot.getPending() == Pending::None, where + " still has something pending");
                    if (state == ClipState::Empty)
                        expectEquals (slot.layerCount.load(), 0, where);
                    else
                    {
                        expectGreaterThan (slot.layerCount.load(), 0, where);
                        expectGreaterThan ((juce::int64) slot.length.load(), (juce::int64) 0, where);
                        expect (slot.audio.load() != nullptr, where + " has no audio");
                        bool sane = true;
                        if (auto* audio = slot.audio.load())
                            for (int64_t i = 0; i < slot.length.load(); ++i)
                                sane = sane && std::isfinite (audio->channel (0)[i]);
                        expect (sane, where + " holds a non-finite sample");
                    }
                }
        }
    }
};

static HandoffSoakTest handoffSoakTest;
