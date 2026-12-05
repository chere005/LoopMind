#include "audio/AudioSetup.h"

#include <juce_events/juce_events.h>
#include <vector>

namespace
{
using Setup = juce::AudioDeviceManager::AudioDeviceSetup;
constexpr auto kScarlett = "Scarlett Test USB";
constexpr auto kMicrophone = "Internal Microphone";
constexpr auto kSpeakers = "Internal Speakers";
constexpr auto kDeviceType = "CoreAudio";
constexpr int kInputCount = 10;
constexpr int kOutputCount = 6;

struct OpenAttempt
{
    double rate;
    int buffer;
    int activeInputs = 0;
};

struct FakeDriver
{
    juce::Array<int> duplexBuffers { 16, 32, 64, 512 };
    juce::Array<double> rates { 44100.0, 48000.0, 88200.0, 96000.0 };
    std::vector<OpenAttempt> duplexAttempts;
    int fixedLatency = 162;
    int minimumBuffer = 16;
    int highRateInputs = kInputCount;
    bool rejectHigherRates = false;
};

class FakeDevice final : public juce::AudioIODevice
{
public:
    FakeDevice (FakeDriver& f, bool scarlettIn, bool scarlettOut)
        : juce::AudioIODevice (scarlettOut ? kScarlett : kSpeakers, kDeviceType),
          fake (f), inputOnScarlett (scarlettIn), outputOnScarlett (scarlettOut) {}

    juce::StringArray getInputChannelNames() override
    {
        return channelNames (inputCount());
    }

    juce::StringArray getOutputChannelNames() override
    {
        return channelNames (outputOnScarlett ? kOutputCount : 2);
    }

    juce::Array<double> getAvailableSampleRates() override { return fake.rates; }
    juce::Array<int> getAvailableBufferSizes() override
    {
        return duplex() ? fake.duplexBuffers : juce::Array<int> { 32, 64, 512 };
    }
    int getDefaultBufferSize() override { return 512; }

    juce::String open (const juce::BigInteger& newInputs, const juce::BigInteger& newOutputs,
                       double rate, int frames) override
    {
        if (duplex())
        {
            fake.duplexAttempts.push_back ({ rate, frames });
            if (frames < fake.minimumBuffer)
                return "The fixture rejected this buffer";
            if (fake.rejectHigherRates && rate > 48000.0)
                return "The fixture rejected this sample rate";
        }
        inputs = newInputs;
        outputs = newOutputs;
        sampleRate = rate;
        const auto extraInputs = inputs.getHighestBit() + 1 - inputCount();
        if (extraInputs > 0)
            inputs.setRange (inputCount(), extraInputs, false);
        if (duplex())
            fake.duplexAttempts.back().activeInputs = inputs.countNumberOfSetBits();
        buffer = frames;
        opened = true;
        return {};
    }

    void close() override
    {
        stop();
        opened = false;
    }
    bool isOpen() override { return opened; }
    void start (juce::AudioIODeviceCallback* newCallback) override
    {
        callback = newCallback;
        if (callback != nullptr)
            callback->audioDeviceAboutToStart (this);
    }
    void stop() override
    {
        if (callback != nullptr)
            callback->audioDeviceStopped();
        callback = nullptr;
    }
    bool isPlaying() override { return callback != nullptr; }
    juce::String getLastError() override { return {}; }
    double getCurrentSampleRate() override { return sampleRate; }
    int getCurrentBufferSizeSamples() override { return buffer; }
    int getCurrentBitDepth() override { return 24; }
    juce::BigInteger getActiveInputChannels() const override { return inputs; }
    juce::BigInteger getActiveOutputChannels() const override { return outputs; }
    int getInputLatencyInSamples() override { return (inputOnScarlett ? fake.fixedLatency - 26 : 1402) + buffer; }
    int getOutputLatencyInSamples() override { return 26 + buffer; }

private:
    bool duplex() const { return inputOnScarlett && outputOnScarlett; }
    int inputCount() const
    {
        if (! inputOnScarlett)
            return 1;
        return sampleRate > 48000.0 ? fake.highRateInputs : kInputCount;
    }

    static juce::StringArray channelNames (int count)
    {
        juce::StringArray names;
        for (int channel = 1; channel <= count; ++channel)
            names.add ("Channel " + juce::String (channel));
        return names;
    }

    FakeDriver& fake;
    bool inputOnScarlett, outputOnScarlett;
    juce::BigInteger inputs, outputs;
    double sampleRate = 44100.0;
    int buffer = 512;
    bool opened = false;
    juce::AudioIODeviceCallback* callback = nullptr;
};

class FakeDeviceType final : public juce::AudioIODeviceType
{
public:
    explicit FakeDeviceType (FakeDriver& f) : juce::AudioIODeviceType (kDeviceType), fake (f) {}

    void scanForDevices() override {}
    juce::StringArray getDeviceNames (bool input) const override
    {
        return { input ? kMicrophone : kSpeakers, kScarlett };
    }
    int getDefaultDeviceIndex (bool) const override { return 0; }
    int getIndexOfDevice (juce::AudioIODevice* device, bool) const override
    {
        return device->getName() == kScarlett ? 1 : 0;
    }
    bool hasSeparateInputsAndOutputs() const override { return true; }
    juce::AudioIODevice* createDevice (const juce::String& output, const juce::String& input) override
    {
        return new FakeDevice (fake, input == kScarlett, output == kScarlett);
    }

private:
    FakeDriver& fake;
};

class FakeManager final : public juce::AudioDeviceManager
{
public:
    explicit FakeManager (FakeDriver& f) : fake (f) {}

    // Supply only the fixture type, preventing both enumeration and opening of real devices.
    void createAudioDeviceTypes (juce::OwnedArray<juce::AudioIODeviceType>& types) override
    {
        types.add (new FakeDeviceType (fake));
    }

    juce::String start (bool paired = false, bool externalOutput = true, double rate = 44100.0, int buffer = 32)
    {
        Setup setup;
        setup.inputDeviceName = paired ? kScarlett : kMicrophone;
        setup.outputDeviceName = externalOutput ? kScarlett : kSpeakers;
        setup.sampleRate = rate;
        setup.bufferSize = buffer;
        setup.useDefaultInputChannels = setup.useDefaultOutputChannels = false;
        setup.inputChannels.setRange (0, paired ? 2 : 1, true);
        setup.outputChannels.setBit (0);
        setup.outputChannels.setBit (externalOutput ? 3 : 1);
        return initialise (8, 8, nullptr, false, {}, &setup);
    }

private:
    FakeDriver& fake;
};

bool isDuplexScarlett (const Setup& s)
{
    return s.inputDeviceName == kScarlett && s.outputDeviceName == kScarlett;
}

class AudioSetupTest final : public juce::UnitTest
{
public:
    AudioSetupTest() : juce::UnitTest ("AudioDeviceSetup", "Audio") {}

    void runTest() override
    {
        juce::ScopedJuceInitialiser_GUI events;

        beginTest ("the explicit profile pairs the existing output, opens all inputs and picks 16 frames");
        {
            FakeDriver fake;
            FakeManager manager (fake);
            const auto startError = manager.start();
            expect (startError.isEmpty(), startError);
            const auto previous = manager.getAudioDeviceSetup();
            expect (lm::audio::recommendedDuplexDevice (manager) == kScarlett);
            expect (fake.duplexAttempts.empty());

            const auto result = lm::audio::configureLowLatency (manager, 0.0, false, {}, true);
            expect (result.isEmpty(), result);
            const auto configured = manager.getAudioDeviceSetup();
            expect (isDuplexScarlett (configured));
            expectEquals (configured.bufferSize, 16);
            expectEquals (configured.sampleRate, 48000.0);
            expectEquals (configured.inputChannels.countNumberOfSetBits(), kInputCount);
            expect (configured.inputChannels[kInputCount - 1]);
            expect (configured.outputChannels == previous.outputChannels);
        }

        beginTest ("the explicit profile expands an already paired two-input setup and saves the effective mask");
        {
            FakeDriver fake;
            FakeManager manager (fake);
            const auto startError = manager.start (true, true, 48000.0, 16);
            expect (startError.isEmpty(), startError);
            const auto previous = manager.getAudioDeviceSetup();
            expectEquals (previous.inputChannels.countNumberOfSetBits(), 2);

            const auto result = lm::audio::configureLowLatency (manager, 0.0, false, {}, true);
            expect (result.isEmpty(), result);
            const auto configured = manager.getAudioDeviceSetup();
            expectEquals (configured.inputChannels.countNumberOfSetBits(), kInputCount);
            expect (configured.outputChannels == previous.outputChannels);
            expectEquals (configured.sampleRate, previous.sampleRate);
            expectEquals (configured.bufferSize, previous.bufferSize);

            const auto saved = manager.createStateXml();
            expect (saved != nullptr);
            if (saved != nullptr)
            {
                FakeManager restored (fake);
                const auto reopen = restored.initialise (8, 8, saved.get(), false);
                expect (reopen.isEmpty(), reopen);
                const auto state = restored.getAudioDeviceSetup();
                expect (isDuplexScarlett (state));
                expectEquals (state.bufferSize, configured.bufferSize);
                expectEquals (state.sampleRate, configured.sampleRate);
                expectEquals (state.inputChannels.countNumberOfSetBits(), kInputCount);
                expect (state.outputChannels == configured.outputChannels);
            }
        }

        beginTest ("a refused 16-frame buffer falls back to 32 on the same interface");
        {
            FakeDriver fake;
            fake.minimumBuffer = 32;
            FakeManager manager (fake);
            const auto startError = manager.start();
            expect (startError.isEmpty(), startError);

            const auto result = lm::audio::configureLowLatency (manager, 0.0, false, {}, true);
            expect (result.isEmpty(), result);
            const auto configured = manager.getAudioDeviceSetup();
            expect (isDuplexScarlett (configured));
            expectEquals (configured.bufferSize, 32);
            expectEquals (configured.inputChannels.countNumberOfSetBits(), kInputCount);
            expectEquals ((int) fake.duplexAttempts.size(), 2);
            if (fake.duplexAttempts.size() == 2)
            {
                expectEquals (fake.duplexAttempts[0].buffer, 16);
                expectEquals (fake.duplexAttempts[1].buffer, 32);
            }
        }

        beginTest ("recorded clips keep their exact sample rate");
        {
            FakeDriver fake;
            FakeManager manager (fake);
            const auto startError = manager.start();
            expect (startError.isEmpty(), startError);

            const auto result = lm::audio::configureLowLatency (manager, 44100.0, false, {}, true);
            expect (result.isEmpty(), result);
            const auto configured = manager.getAudioDeviceSetup();
            expectEquals (configured.sampleRate, 44100.0);
            expectEquals (configured.bufferSize, 16);
            expectEquals ((int) fake.duplexAttempts.size(), 1);
            if (! fake.duplexAttempts.empty())
                expectEquals (fake.duplexAttempts.front().rate, 44100.0);
        }

        beginTest ("startup prefers 32 frames at 48 kHz on a paired external interface");
        {
            FakeDriver fake;
            FakeManager manager (fake);
            const auto startError = manager.start (false, false);
            expect (startError.isEmpty(), startError);
            expect (lm::audio::recommendedDuplexDevice (manager) == kScarlett);
            expect (fake.duplexAttempts.empty());

            const auto result = lm::audio::configureLowLatency (manager, 0.0, true);
            expect (result.isEmpty(), result);
            const auto configured = manager.getAudioDeviceSetup();
            expect (isDuplexScarlett (configured));
            expectEquals (configured.sampleRate, 48000.0);
            expectEquals (configured.bufferSize, 32);
            expectEquals ((int) fake.duplexAttempts.size(), 1);
        }

        beginTest ("startup can use 16 frames when 32 is unavailable");
        {
            FakeDriver fake;
            fake.duplexBuffers = { 16, 512 };
            FakeManager manager (fake);
            const auto startError = manager.start();
            expect (startError.isEmpty(), startError);

            const auto result = lm::audio::configureLowLatency (manager, 0.0, true);
            expect (result.isEmpty(), result);
            expectEquals (manager.getAudioDeviceSetup().bufferSize, 16);
        }

        beginTest ("rejected optional higher rates restore the working 48 kHz setup");
        {
            FakeDriver fake;
            fake.fixedLatency = 288;
            fake.rejectHigherRates = true;
            FakeManager manager (fake);
            const auto startError = manager.start();
            expect (startError.isEmpty(), startError);

            const auto result = lm::audio::configureLowLatency (manager, 0.0, false, {}, true);
            expect (result.isEmpty(), result);
            const auto configured = manager.getAudioDeviceSetup();
            expect (isDuplexScarlett (configured));
            expectEquals (configured.sampleRate, 48000.0);
            expectEquals (configured.bufferSize, 16);
            expectEquals (configured.inputChannels.countNumberOfSetBits(), kInputCount);
            bool triedHigherRate = false;
            for (const auto& attempt : fake.duplexAttempts)
                triedHigherRate = triedHigherRate || attempt.rate > 48000.0;
            expect (triedHigherRate);
        }

        beginTest ("optional higher rates that lose inputs restore all inputs at 48 kHz");
        {
            FakeDriver fake;
            fake.fixedLatency = 288;
            fake.highRateInputs = 8;
            FakeManager manager (fake);
            const auto startError = manager.start();
            expect (startError.isEmpty(), startError);
            const auto previous = manager.getAudioDeviceSetup();

            const auto result = lm::audio::configureLowLatency (manager, 0.0, false, {}, true);
            expect (result.isEmpty(), result);
            const auto configured = manager.getAudioDeviceSetup();
            expect (isDuplexScarlett (configured));
            expectEquals (configured.sampleRate, 48000.0);
            expectEquals (configured.bufferSize, 16);
            expectEquals (configured.inputChannels.countNumberOfSetBits(), kInputCount);
            expect (configured.inputChannels[kInputCount - 1]);
            expect (configured.outputChannels == previous.outputChannels);
            int successfulLimitedTrials = 0;
            for (const auto& attempt : fake.duplexAttempts)
                if (attempt.rate > 48000.0 && attempt.activeInputs == fake.highRateInputs)
                    ++successfulLimitedTrials;
            expectEquals (successfulLimitedTrials, 2);
        }
    }
};

AudioSetupTest audioSetupTest;
} // namespace
