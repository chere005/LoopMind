#include "TestRig.h"

namespace
{
using namespace lm;
using namespace lmtest;
using CommandType = Command::Type;

class TestGain final : public InputProcessor
{
public:
    explicit TestGain (float gain) : multiplier (gain) {}
    void prepare (double, int) override {}
    int latencySamples() const noexcept override { return 0; }
    void process (float* const* channels, int count, int samples) noexcept override
    {
        for (int channel = 0; channel < count; ++channel)
            for (int i = 0; i < samples; ++i)
                channels[channel][i] *= multiplier;
    }

private:
    float multiplier;
};

void silenceMonitors (Rig& rig)
{
    rig.source = [] (int64_t, int) { return 0.0f; };
    for (int track = 0; track < kMaxTracks; ++track)
        rig.engine->trackParams (track).monitor.store (false);
}

class MixerTests : public juce::UnitTest
{
public:
    MixerTests() : juce::UnitTest ("MixerRouting", "LoopMind") {}

    void runTest() override
    {
        beginTest ("Stereo input trim feeds the recording; an audio track's loop reaches the output meter as recorded");
        {
            Rig r (48000, 0.1);
            silenceMonitors (r);
            r.source = [] (int64_t, int channel) { return channel == 0 ? 0.125f : -0.25f; };
            auto& track = r.engine->trackParams (0);
            track.stereoInput.store (true);   // a stereo pair: not the (mono) board input, its own trim
            track.inputTrim.store (2.0f);
            expect (! r.engine->recordsBoardInput (0));
            r.run (16000);
            r.post (CommandType::SetQuantize, 0, 0, (int) Quantize::Off);
            r.cycle (0, 0);
            r.run (1024);
            r.cycleNow (0, 0);
            expect (r.state (0, 0) == ClipState::Playing);
            expectEquals ((int) r.length (0, 0), 1024);
            r.run (2 * r.declick());   // the fold over the take's seam, and the loop has faded in
            expectEquals (r.sample (0, 0, 500), 0.25f);
            expectEquals (r.sample (0, 0, 500, 1), -0.5f);
            // (a steady input: the take's fade-in and the fold of its end sum to the same level)
            expectWithinAbsoluteError (r.sample (0, 0, 10), 0.25f, 2.0e-6f);
            expectWithinAbsoluteError (r.sample (0, 0, 10, 1), -0.5f, 2.0e-6f);
            expectWithinAbsoluteError (track.inputMeter.peakLeft.load(), 0.25f, 2.0e-6f);
            expectWithinAbsoluteError (track.inputMeter.peakRight.load(), 0.5f, 2.0e-6f);
            expectWithinAbsoluteError (track.outputMeter.peakRight.load(), 0.5f, 2.0e-6f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("An instrument track records through its effects, and its loop reaches the output meter as recorded");
        {
            Rig r (48000, 0.1);
            silenceMonitors (r);
            auto owned = std::make_unique<SignalInstrument> (0.5f);
            auto* instrument = owned.get();
            r.engine->setTrackInstrument (0, std::move (owned));
            auto& track = r.engine->trackParams (0);
            auto gain = defaultFxSlot (FxType::Gain);
            gain.values[0] = juce::Decibels::gainToDecibels (0.5f);
            r.engine->setTrackChain (0, std::make_unique<MixerFxStack> (FxStackConfig { gain }));
            r.run (16000);
            r.post (CommandType::SetQuantize, 0, 0, (int) Quantize::Off);
            r.cycle (0, 0);
            r.run (960);
            instrument->signal = [] (int64_t) { return 0.0f; };   // the sound ends with the take: nothing rings on into the loop
            r.cycleNow (0, 0);
            expect (r.state (0, 0) == ClipState::Playing);
            // through its -6 dB, after the 5 ms an instrument take fades in over (Engine::kLoopDeclickSeconds)
            expectWithinAbsoluteError (r.sample (0, 0, 10), 0.25f * r.fadeIn (10), 1.0e-6f);
            expectWithinAbsoluteError (r.sample (0, 0, r.declick()), 0.25f, 1.0e-6f);
            expectWithinAbsoluteError (r.sample (0, 0, 959), 0.25f, 1.0e-6f);
            r.run (16000);
            expectWithinAbsoluteError (r.sample (0, 0, 10), 0.25f * r.fadeIn (10), 1.0e-6f);   // (a silent tail added nothing)
            expectWithinAbsoluteError (track.outputMeter.peakRight.load(), 0.25f, 2.0e-4f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("Physical inputs 9 and 10 map to packed mono and stereo recordings");
        {
            Rig r (48000, 0.1);
            silenceMonitors (r);
            r.engine->audioStopped();
            r.numIn = 3;
            r.numOut = 4;
            r.in.resize (3, std::vector<float> (8192, 0.0f));
            r.out.resize (4, std::vector<float> (8192, 0.0f));
            r.engine->setChannelMaps ({ 0, 8, 9 }, { 0, 1, 2, 3 });
            r.source = [] (int64_t, int packedChannel)
            {
                constexpr std::array<float, 3> signals { 0.5f, 0.125f, -0.375f };
                return signals[(size_t) packedChannel];
            };

            auto& stereo = r.engine->trackParams (0);
            stereo.inputChannel.store (8);
            stereo.stereoInput.store (true);
            auto& mono = r.engine->trackParams (1);
            mono.inputChannel.store (9);
            mono.outputChannel.store (2);

            r.post (CommandType::SetQuantize, 0, 0, (int) Quantize::Off);
            r.cycle (0, 0);
            r.cycle (1, 0);
            r.run (768);
            r.cycle (0, 0);
            r.cycle (1, 0);
            r.block (64);

            expect (r.state (0, 0) == ClipState::Playing);
            expect (r.state (1, 0) == ClipState::Playing);
            expectEquals (r.slot (0, 0).channels.load(), 2);
            expectEquals (r.slot (1, 0).channels.load(), 1);
            // the takes' seams are folded, the loops have faded in (5 ms each) and their buffers have
            // been shrunk to the loops; the next block plays loop samples 256 .. 319
            r.run (960);
            r.block (64);
            expectEquals ((int) ((r.pos() - 64 - r.anchor (0, 0)) % r.length (0, 0)), 256);
            expectEquals (r.sample (0, 0, 266, 0), 0.125f);
            expectEquals (r.sample (0, 0, 266, 1), -0.375f);
            expectEquals (r.sample (1, 0, 266), -0.375f);
            expectWithinAbsoluteError (r.sample (0, 0, 10, 0), 0.125f, 1.0e-7f);    // (the seam, a steady input)
            expectWithinAbsoluteError (r.sample (0, 0, 10, 1), -0.375f, 1.0e-7f);
            expectEquals (r.out[0][10], 0.125f);
            expectEquals (r.out[1][10], -0.375f);
            expectEquals (r.out[2][10], -0.375f);
            expectEquals (r.out[3][10], -0.375f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("Overdub layers average in playback and keep their raw audio and relative fader");
        {
            Rig r (48000, 0.1);
            silenceMonitors (r);
            r.source = [] (int64_t, int) { return 0.25f; };
            r.post (CommandType::SetQuantize, 0, 0, (int) Quantize::Off);
            r.cycle (0, 0);
            r.run (768);
            r.cycleNow (0, 0);
            r.run (16000);
            expectEquals (r.out[0][0], 0.25f);

            r.cycle (0, 0);
            r.run (768);
            r.cycleNow (0, 0);
            r.run (16000);
            expectEquals (r.slot (0, 0).layerCount.load(), 2);
            expectEquals (r.sample (0, 0, 10), 0.5f);
            expectWithinAbsoluteError (r.out[0][0], 0.25f, 2.0e-6f);

            r.engine->trackParams (0).volume.store (0.4f);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], 0.1f, 2.0e-6f);
            r.post (CommandType::Undo);
            r.run (16000);
            expectEquals (r.slot (0, 0).layerCount.load(), 1);
            expectEquals (r.sample (0, 0, 10), 0.25f);
            expectWithinAbsoluteError (r.out[0][0], 0.1f, 2.0e-6f);
            r.post (CommandType::Redo);
            r.run (16000);
            expectEquals (r.slot (0, 0).layerCount.load(), 2);
            expectEquals (r.sample (0, 0, 10), 0.5f);
            expectWithinAbsoluteError (r.out[0][0], 0.1f, 2.0e-6f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("Nested buses sum tracks with a post-fader send and route to sparse hardware pairs");
        {
            Rig r (48000, 0.1);
            silenceMonitors (r);
            r.numOut = 4;
            r.out.resize (4, std::vector<float> (8192, 0.0f));
            r.engine->audioStopped();
            r.engine->setChannelMaps ({ 0, 1 }, { 0, 1, 6, 7 });

            auto& first = r.engine->trackParams (0);
            first.volume.store (0.5f);
            first.outputBus.store (4);
            first.sendBus.store (2);
            first.sendLevel.store (0.25f);
            r.engine->trackParams (1).outputBus.store (1);
            r.engine->busParams (4).volume.store (0.5f);
            r.engine->busParams (1).outputChannel.store (6);
            r.engine->busParams (1).volume.store (0.5f);
            expect (r.engine->setBusOutputBus (4, 1));
            expect (! r.engine->setBusOutputBus (1, 4));
            expect (! r.engine->setBusOutputBus (1, 1));
            expect (! r.engine->setBusOutputBus (1, kMixerBusCount));
            expectEquals (r.engine->getBusOutputBus (1), kMixerHardware);
            expectEquals (r.engine->getBusOutputBus (4), 1);

            r.engine->setBusChain (4, std::make_unique<TestGain> (2.0f));
            r.engine->setOutputChain (3, std::make_unique<TestGain> (0.5f));
            r.engine->outputParams (3).volume.store (0.5f);
            r.engine->setMasterVolume (0.5f);

            std::array<float, 512> l, right, mono;
            l.fill (0.25f);
            right.fill (0.5f);
            mono.fill (0.125f);
            const float* stereo[] { l.data(), right.data() };
            const float* second[] { mono.data() };
            expect (r.engine->installClip (0, 0, stereo, 2, (int64_t) l.size()));
            expect (r.engine->installClip (1, 0, second, 1, (int64_t) mono.size()));
            r.run (16000);
            r.post (CommandType::SetQuantize, 0, 0, (int) Quantize::Off);
            r.post (CommandType::LaunchScene);
            r.run (r.declick());   // the loops fade in over 5 ms
            r.block (64);
            // both loops end on hardware pair 6/7 and each keeps its full level (no 1/N split)
            expectWithinAbsoluteError (r.engine->busParams (4).meter.peakRight.load(), 0.25f, 2.0e-6f);
            expectWithinAbsoluteError (r.engine->busParams (1).meter.peakRight.load(), 0.1875f, 2.0e-6f);
            expectWithinAbsoluteError (r.engine->outputParams (3).meter.peakRight.load(), 0.0234375f, 2.0e-6f);
            expectWithinAbsoluteError (r.out[0][10], 0.015625f, 2.0e-6f);
            expectWithinAbsoluteError (r.out[1][10], 0.03125f, 2.0e-6f);
            expectWithinAbsoluteError (r.out[2][10], 0.015625f, 2.0e-6f);
            expectWithinAbsoluteError (r.out[3][10], 0.0234375f, 2.0e-6f);

            r.engine->setBusChain (4, nullptr);
            r.block (64);
            expectWithinAbsoluteError (r.out[3][10], 0.015625f, 2.0e-6f);
            r.engine->busParams (1).mute.store (true);
            r.run (16000);
            expectEquals (r.out[2][0], 0.0f);
            expectEquals (r.out[3][0], 0.0f);
            expectWithinAbsoluteError (r.out[1][0], 0.03125f, 2.0e-6f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("A loop added on a shared destination leaves the other loops, the monitor and another mix alone");
        {
            Rig r (48000, 0.1);
            silenceMonitors (r);
            r.numOut = 4;
            r.out.resize (4, std::vector<float> (8192, 0.0f));
            r.engine->audioStopped();
            r.engine->setChannelMaps ({ 0, 1 }, { 0, 1, 6, 7 });
            r.source = [] (int64_t, int) { return 0.125f; };
            r.engine->trackParams (3).monitor.store (true);
            auto& second = r.engine->trackParams (1);
            second.outputBus.store (4);
            expect (r.engine->setBusOutputBus (4, 2));
            r.engine->trackParams (2).outputBus.store (1);
            r.engine->busParams (1).outputChannel.store (6);
            r.post (CommandType::SetQuantize, 0, 0, (int) Quantize::Off);

            std::array<float, 512> shared, separate;
            shared.fill (0.5f);
            separate.fill (0.375f);
            const float* samples[] { shared.data() };
            const float* other[] { separate.data() };
            expect (r.engine->installClip (0, 0, samples, 1, (int64_t) shared.size()));
            expect (r.engine->installClip (1, 0, samples, 1, (int64_t) shared.size()));
            expect (r.engine->installClip (2, 0, other, 1, (int64_t) separate.size()));
            r.post (CommandType::Launch, 0, 0);
            r.post (CommandType::Launch, 2, 0);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], 0.625f, 2.0e-6f);
            expectWithinAbsoluteError (r.out[2][0], 0.375f, 2.0e-6f);

            r.post (CommandType::Launch, 1, 0);
            r.block (64);
            expectWithinAbsoluteError (r.out[0][63], 0.5f + 0.5f * r.playFadeIn (63) + 0.125f, 2.0e-6f);   // it fades in over 5 ms
            r.run (r.declick());
            r.block (64);
            expectWithinAbsoluteError (r.out[0][63], 1.125f, 2.0e-6f);   // 0.5 + 0.5 + monitor 0.125
            expectWithinAbsoluteError (r.out[2][0], 0.375f, 2.0e-6f);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], 1.125f, 2.0e-6f);
            expectWithinAbsoluteError (r.out[2][0], 0.375f, 2.0e-6f);

            second.volume.store (0.5f);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], 0.875f, 2.0e-6f);
            expectWithinAbsoluteError (r.out[2][0], 0.375f, 2.0e-6f);
            r.engine->busParams (2).mute.store (true);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], 0.625f, 2.0e-6f);
            expectWithinAbsoluteError (r.out[2][0], 0.375f, 2.0e-6f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("A second playing track does not change the first loop level");
        {
            Rig r (48000, 0.1);
            silenceMonitors (r);
            r.post (CommandType::SetQuantize, 0, 0, (int) Quantize::Off);
            std::array<float, 512> loop;
            loop.fill (0.25f);
            const float* samples[] { loop.data() };
            expect (r.engine->installClip (0, 0, samples, 1, (int64_t) loop.size()));
            expect (r.engine->installClip (1, 0, samples, 1, (int64_t) loop.size()));
            r.post (CommandType::Launch, 0, 0);
            r.run (16000);
            const auto alone = r.engine->trackParams (0).outputMeter.peakLeft.load();
            expect (alone > 0.2f);

            r.post (CommandType::Launch, 1, 0);
            r.run (16000);
            r.engine->trackParams (0).outputMeter.peakLeft.store (0.0f);
            r.run (512);
            const auto together = r.engine->trackParams (0).outputMeter.peakLeft.load();
            expectWithinAbsoluteError (together, alone, 1.0e-5f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("The output soft limiter leaves normal levels alone and keeps a hot sum under 0 dBFS");
        {
            Rig r (48000, 0.1, 0, 4, true);
            silenceMonitors (r);
            r.post (CommandType::SetQuantize, 0, 0, (int) Quantize::Off);
            std::array<float, 512> loop;
            loop.fill (0.4f);
            const float* samples[] { loop.data() };
            for (int t = 0; t < 3; ++t)
                expect (r.engine->installClip (t, 0, samples, 1, (int64_t) loop.size()));
            r.post (CommandType::Launch, 0, 0);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], 0.4f, 1.0e-6f);   // below -1 dBFS: untouched

            r.post (CommandType::Launch, 1, 0);
            r.post (CommandType::Launch, 2, 0);
            r.run (16000);
            expect (r.out[0][0] < 1.0f && r.out[0][0] > 0.95f, juce::String (r.out[0][0]));   // the compensated sum still reaches the limiter
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("The app leaves one and two loops alone, then progressively compensates denser mixes");
        {
            expectWithinAbsoluteError (EngineConfig {}.outputHeadroomDb, -4.5f, 1.0e-6f);
            Rig r (48000, 0.1, 0, 4, true, true, EngineConfig {}.outputHeadroomDb);
            silenceMonitors (r);
            r.post (CommandType::SetQuantize, 0, 0, (int) Quantize::Off);
            std::array<float, 512> loop;
            loop.fill (0.3f);
            const float* samples[] { loop.data() };
            for (int t = 0; t < 3; ++t)
                expect (r.engine->installClip (t, 0, samples, 1, (int64_t) loop.size()));
            r.post (CommandType::Launch, 0, 0);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], 0.3f * 0.595662f, 1.0e-4f);   // base -4.5 dB
            r.post (CommandType::Launch, 1, 0);
            r.run (16000);
            const float two = 0.6f * 0.595662f;
            expectWithinAbsoluteError (r.out[0][0], two, 1.0e-4f);
            r.post (CommandType::Launch, 2, 0);
            r.run (16000);
            const float three = 0.9f * 0.595662f * std::sqrt (2.0f / 3.0f);
            expectWithinAbsoluteError (r.out[0][0], three, 1.0e-4f);
            auto& third = r.engine->trackParams (2);
            third.mute.store (true);
            r.block (32);
            expectWithinAbsoluteError (r.out[0][0], three, 0.002f);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], two, 1.0e-4f);
            third.mute.store (false);
            third.volume.store (0.0f);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], two, 1.0e-4f);
            third.volume.store (1.0f);
            third.outputChannel.store (2);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], two, 1.0e-4f);
            third.outputChannel.store (0);
            third.outputBus.store (1);
            r.engine->busParams (1).mute.store (true);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], two, 1.0e-4f);
            r.engine->busParams (1).mute.store (false);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], three, 1.0e-4f);
            third.solo.store (true);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], two / 2, 1.0e-4f);
            third.solo.store (false);
            r.post (CommandType::StopTrack, 2, 0);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], two, 1.0e-4f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("Stopping and restarting a compensated loop keep its fading audio continuous");
        {
            Rig r (48000, 0.1);
            silenceMonitors (r);
            r.post (CommandType::SetQuantize, 0, 0, (int) Quantize::Off);
            std::array<float, 512> loop;
            loop.fill (0.25f);
            const float* data[] { loop.data() };
            for (int t = 0; t < 3; ++t)
                expect (r.engine->installClip (t, 0, data, 1, (int64_t) loop.size()));
            r.post (CommandType::LaunchScene, 0, 0);
            r.block ((int) r.declick());
            const auto three = 0.75f * std::sqrt (2.0f / 3.0f);
            expectWithinAbsoluteError (r.out[0][(size_t) r.lastBlock - 1], three, 1.0e-5f);

            // A constant signal isolates the gain changes. The third loop can move by at
            // most two 5 ms fade steps per sample, including the overlap on a quick restart.
            const auto maxStep = 2.0f * 0.25f / (float) r.declick();
            for (auto action : { CommandType::StopTrack, CommandType::Launch })
            {
                const auto last = r.out[0][(size_t) r.lastBlock - 1];
                r.post (action, 2, 0);
                r.block ((int) r.declick() / 2);
                expectLessThan (std::abs (r.out[0][0] - last), maxStep);
                expect (r.state (2, 0) == (action == CommandType::Launch ? ClipState::Playing : ClipState::Stopped));
            }
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], three, 1.0e-5f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("Dense loop compensation follows nested bus faders and counts each sending track once");
        {
            Rig r (48000, 0.1, 0, 8);
            silenceMonitors (r);
            std::array<float, 512> loop;
            loop.fill (0.125f);
            const float* data[] { loop.data() };
            for (int t = 0; t < 8; ++t)
            {
                expect (r.engine->installClip (t, 0, data, 1, (int64_t) loop.size()));
                if (t >= 4) r.engine->trackParams (t).outputBus.store (1);
            }
            expect (r.engine->setBusOutputBus (1, 2));
            r.post (CommandType::LaunchScene, 0, 0);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], 0.5f, 1.0e-5f);   // eight at unity
            r.engine->busParams (2).volume.store (0.5f);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], 0.75f * std::sqrt (2.0f / 5.0f), 1.0e-5f);
            r.engine->busParams (2).mute.store (true);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], 0.5f * std::sqrt (0.5f), 1.0e-5f);
            r.engine->trackParams (0).sendBus.store (3);
            r.engine->trackParams (0).sendLevel.store (1.0f);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], 0.625f * std::sqrt (0.5f), 1.0e-5f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("Individual loop stems keep their own level in a dense mix");
        {
            Engine::StemCapture stems;
            std::array<float, 512> left {}, right {};
            stems.channels[2] = { left.data(), right.data() };
            Rig r (48000, 0.1);
            silenceMonitors (r);
            r.engine->offlineStems = &stems;
            std::array<float, 512> loop;
            loop.fill (0.25f);
            const float* data[] { loop.data() };
            for (int t = 0; t < 3; ++t)
                expect (r.engine->installClip (t, 0, data, 1, (int64_t) loop.size()));
            r.post (CommandType::LaunchScene, 0, 0);
            r.block ((int) left.size());
            expectWithinAbsoluteError (left.back(), 0.25f, 1.0e-6f);
            expectWithinAbsoluteError (right.back(), 0.25f, 1.0e-6f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("Live monitor stays at unity above the base output trim");
        {
            const auto liveOut = [] (float headroomDb, float liftDb)
            {
                Rig r (48000, 0.1, 0, 4, true, true, headroomDb, liftDb);
                r.source = [] (int64_t, int c) { return c == 0 ? 0.2f : 0.0f; };
                r.run (16000);
                return std::abs (r.out[0][0]);
            };
            const auto exact = liveOut (0.0f, 0.0f);
            expect (exact > 0.01f, juce::String (exact));
            const EngineConfig app;
            expectWithinAbsoluteError (app.liveMonitorLiftDb, 4.5f, 1.0e-6f);
            const auto lifted = liveOut (app.outputHeadroomDb, app.liveMonitorLiftDb);
            expectWithinAbsoluteError (lifted / exact, 1.0f, 1.0e-3f);
        }

        beginTest ("three playing loops leave room for a live fourth track without changing its dry recording");
        {
            const EngineConfig app;
            Rig r (48000, 2.0, 0, 4, true, true, app.outputHeadroomDb, app.liveMonitorLiftDb);
            silenceMonitors (r);
            r.engine->trackParams (3).monitor.store (true);
            r.source = [] (int64_t, int) { return 0.3f; };
            std::array<float, 480> samples;
            samples.fill (0.3f);
            const float* data[] { samples.data() };
            for (int t = 0; t < 3; ++t)
                expect (r.engine->installClip (t, 0, data, 1, (int64_t) samples.size()));
            r.post (CommandType::Select, 3, 0);
            r.post (CommandType::LaunchScene, 0, 0);
            r.cycle (3, 0);
            r.run (16000);
            const auto mix = r.out[0][0];
            logMessage ("Three loops plus live at 0.3 each, output " + juce::String (mix, 4));
            expectWithinAbsoluteError (mix, 0.3f + 0.9f * 0.595662f * std::sqrt (2.0f / 3.0f), 1.0e-4f);
            expectLessThan (mix, 0.89125f);   // below the -1 dBFS limiter knee
            expectWithinAbsoluteError (r.sample (3, 0, 12000), 0.3f, 1.0e-6f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("Five aligned loop peaks plus live audio stay below the limiter knee at 0.3 each");
        {
            const EngineConfig app;
            Rig r (48000, 2.0, 0, 6, true, true, app.outputHeadroomDb, app.liveMonitorLiftDb);
            silenceMonitors (r);
            r.engine->trackParams (5).monitor.store (true);
            r.source = [] (int64_t, int) { return 0.3f; };
            std::array<float, 480> samples;
            samples.fill (0.3f);
            const float* data[] { samples.data() };
            for (int t = 0; t < 5; ++t)
                expect (r.engine->installClip (t, 0, data, 1, (int64_t) samples.size()));
            r.post (CommandType::Select, 5, 0);
            r.post (CommandType::LaunchScene, 0, 0);
            r.run (16000);
            const auto peak = r.engine->outputParams (0).meter.peakLeft.load();
            logMessage ("Five loops plus live at 0.3 each, pre-limiter peak " + juce::String (peak, 4));
            expectWithinAbsoluteError (r.out[0][0], 0.3f + 1.5f * 0.595662f * std::sqrt (2.0f / 5.0f), 1.0e-4f);
            expectLessThan (peak, 0.89125f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("Click bypasses output inserts and follows the physical output fader");
        {
            Rig r (48000, 0.1);
            silenceMonitors (r);
            r.engine->setOutputChain (0, std::make_unique<TestGain> (0.0f));
            r.post (CommandType::SetMetronome, 0, 0, 1);
            r.post (CommandType::TransportPlay);
            r.block (64);
            expect (r.out[0][1] > 0.0f);
            expect (r.engine->outputParams (0).meter.peakLeft.load() > 0.0f);

            r.engine->outputParams (0).mute.store (true);
            r.runTo (24000);
            r.block (64);
            expectEquals (r.out[0][1], 0.0f);
            expectEquals (r.out[1][1], 0.0f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("Stream out copies a pair's mix to another pair at its own level, without the click");
        {
            Rig r (48000, 0.1);
            r.engine->audioStopped();
            r.numIn = 1;
            r.numOut = 6;
            r.in.resize (1, std::vector<float> (8192, 0.0f));
            r.out.resize (6, std::vector<float> (8192, 0.0f));
            r.engine->setChannelMaps ({ 0 }, { 0, 1, 2, 3, 4, 5 });
            silenceMonitors (r);
            r.source = [] (int64_t, int) { return 0.25f; };
            r.engine->trackParams (0).monitor.store (true);
            auto& stream = r.engine->streamParams();
            r.run (16000);
            expect (std::abs (r.out[0][10]) > 0.1f);
            expectEquals (r.out[4][10], 0.0f);   // off by default

            stream.destination.store (2);
            r.run (16000);
            expectWithinAbsoluteError (r.out[4][10], r.out[0][10], 2.0e-6f);
            expectWithinAbsoluteError (r.out[5][10], r.out[1][10], 2.0e-6f);
            expect (stream.meter.peakLeft.load() > 0.1f);

            r.engine->outputParams (0).volume.store (0.0f);   // the copy is taken before the source fader
            stream.volume.store (0.5f);
            r.run (16000);
            expectEquals (r.out[0][10], 0.0f);
            expectWithinAbsoluteError (r.out[4][10], 0.125f, 2.0e-6f);
            r.engine->outputParams (0).volume.store (1.0f);
            stream.volume.store (1.0f);

            stream.destination.store (0);   // the same pair as the source: off
            r.run (16000);
            expectEquals (r.out[4][10], 0.0f);
            expectWithinAbsoluteError (r.out[0][10], 0.25f, 2.0e-6f);

            stream.destination.store (2);
            stream.mute.store (true);
            r.run (16000);
            expectEquals (r.out[4][10], 0.0f);
            stream.mute.store (false);

            silenceMonitors (r);   // only the click is left on pair 1/2
            r.post (CommandType::SetMetronome, 0, 0, 1);
            r.post (CommandType::TransportPlay);
            r.run (2000);
            const auto clickPeak = [&r] (size_t channel)
            {
                float peak = 0.0f;
                r.onBlock = [&] (int n) { for (int i = 0; i < n; ++i) peak = std::max (peak, std::abs (r.out[channel][(size_t) i])); };
                r.run (48000);
                r.onBlock = nullptr;
                return peak;
            };
            expect (clickPeak (0) > 0.01f);
            expectEquals (clickPeak (4), 0.0f);
            stream.includeClick.store (true);
            expect (clickPeak (4) > 0.01f);
            expectEquals (r.callbackAllocations, 0LL);
        }
    }
};

static MixerTests mixerTests;
} // namespace
