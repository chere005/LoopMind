#include "audio/AudioReconnect.h"
#include "audio/AudioSetup.h"
#include "audio/ClipRateChange.h"
#include "audio/DeviceStatus.h"
#include "TestRig.h"
#include "VirtualMidiPort.h"
#include "engine/Types.h"
#include "midi/MidiInputRouter.h"
#include "model/AppSettings.h"
#include "model/LoopStack.h"
#include "model/Project.h"
#include "model/SongModel.h"

#include <juce_events/juce_events.h>
#include <atomic>
#include <thread>
#include <vector>

namespace
{
using Setup = juce::AudioDeviceManager::AudioDeviceSetup;
constexpr auto kScarlett = "Scarlett Test USB";
constexpr auto kMicrophone = "Internal Microphone";
constexpr auto kSpeakers = "Internal Speakers";
constexpr auto kDeviceType = "CoreAudio";
constexpr auto kOtherType = "ASIO";
constexpr auto kOtherDriver = "Other ASIO driver";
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

    // reconnect: the Scarlett on USB
    bool scarlettPresent = true;
    bool listsAbsent = true;          // ASIO: the driver stays listed (registry) while unplugged
    bool companionEndpoints = false;  // a second type ("Windows Audio") lists its endpoints
    int failOpens = 0;                // the next opens fail although the unit is there
    int scarlettOpens = 0;
    uint64_t callbacks = 0;           // audio callbacks delivered (the engine's block counter)
    double presentOpenMs = 0.0;       // how long an open of the present unit holds the thread
    double absentOpenMs = 0.0;        // how long an open of the absent unit holds the thread
    double clockMs = 0.0;             // the reconnect's clock: a slow open advances it
    bool failOthers = false;          // opening the built-in microphone / speakers fails
    bool silent = false;              // a device opened now is "playing" but delivers no callbacks
    bool microphonePresent = true;    // the separate input device of a split setup
    bool builtIn = true;              // false: the interface is the computer's only endpoint
    bool otherType = false;           // another type ("ASIO") always lists a driver
    bool otherTypeOpens = false;      // ... which opens and plays
};

class FakeDevice final : public juce::AudioIODevice
{
public:
    FakeDevice (FakeDriver& f, bool scarlettIn, bool scarlettOut, const char* name = nullptr, const char* type = kDeviceType)
        : juce::AudioIODevice (name != nullptr ? name : scarlettOut ? kScarlett : kSpeakers, type),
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
        if (! (inputOnScarlett || outputOnScarlett) && fake.failOthers)
            return "The fixture refused this device";
        if (! inputOnScarlett && ! fake.microphonePresent)
            return "No such microphone";
        dead = fake.silent;
        if (inputOnScarlett || outputOnScarlett)
        {
            ++fake.scarlettOpens;
            if (! fake.scarlettPresent)
            {
                fake.clockMs += fake.absentOpenMs;
                return "No such device";
            }
            fake.clockMs += fake.presentOpenMs;
            if (fake.failOpens > 0)
            {
                --fake.failOpens;
                return "Can't create i/o buffers";
            }
        }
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

    /** One audio callback, if the device really runs. */
    void pump()
    {
        if (opened && callback != nullptr && ! dead)
            ++fake.callbacks;
    }

    /** JUCE's combined device (separate input and output) on a rate, buffer or device event: it
        closes at once and restarts about 100 ms later (AudioIODeviceCombiner::restartAsync). */
    void combinerCloses() { pendingCallback = callback; close(); }
    void combinerRestarts()
    {
        if (open (juce::BigInteger (inputs), juce::BigInteger (outputs), sampleRate, buffer).isEmpty())
            start (pendingCallback);
    }

    /** What JUCE's ASIO device does 500 ms after a driver reset request: close, reopen with the
        same setup and restart the old callback even when the reopen failed (not open, "playing"). */
    void driverReset()
    {
        auto* old = callback;
        close();
        open (juce::BigInteger (inputs), juce::BigInteger (outputs), sampleRate, buffer);
        if (old != nullptr)
            start (old);
    }

    bool dead = false;   // open and "playing", but the driver delivers no callbacks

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
    juce::AudioIODeviceCallback* pendingCallback = nullptr;
};

class FakeDeviceType final : public juce::AudioIODeviceType
{
public:
    explicit FakeDeviceType (FakeDriver& f) : juce::AudioIODeviceType (kDeviceType), fake (f) {}

    void scanForDevices() override {}
    juce::StringArray getDeviceNames (bool input) const override
    {
        juce::StringArray names;
        if (fake.builtIn && (! input || fake.microphonePresent))
            names.add (input ? kMicrophone : kSpeakers);
        if (fake.scarlettPresent || fake.listsAbsent)
            names.add (kScarlett);
        return names;
    }
    /** The type's own device-change notification (WASAPI's, or ASIO's after a reset). */
    void announce() { callDeviceChangeListeners(); }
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

/** The interface's endpoints as another driver type lists them (a USB interface also shows up
    in Windows Audio). Never opened. */
class FakeEndpointType final : public juce::AudioIODeviceType
{
public:
    explicit FakeEndpointType (FakeDriver& f) : juce::AudioIODeviceType ("Windows Audio"), fake (f) {}

    void scanForDevices() override {}
    juce::StringArray getDeviceNames (bool input) const override
    {
        juce::StringArray names { input ? "Microphone (Realtek)" : "Speakers (Realtek)" };
        if (fake.scarlettPresent)
            names.add (input ? "Analogue 1 + 2 (Scarlett Test USB)" : "Speakers (Scarlett Test USB)");
        return names;
    }
    int getDefaultDeviceIndex (bool) const override { return 0; }
    int getIndexOfDevice (juce::AudioIODevice*, bool) const override { return -1; }
    bool hasSeparateInputsAndOutputs() const override { return true; }
    juce::AudioIODevice* createDevice (const juce::String&, const juce::String&) override { return nullptr; }

private:
    FakeDriver& fake;
};

/** Another driver type that lists a driver whatever is plugged in (ASIO lists the registry). JUCE
    moves to it by itself when the chosen type lists nothing. */
class FakeOtherType final : public juce::AudioIODeviceType
{
public:
    explicit FakeOtherType (FakeDriver& f) : juce::AudioIODeviceType (kOtherType), fake (f) {}

    void scanForDevices() override {}
    juce::StringArray getDeviceNames (bool) const override { return { kOtherDriver }; }
    int getDefaultDeviceIndex (bool) const override { return 0; }
    int getIndexOfDevice (juce::AudioIODevice*, bool) const override { return 0; }
    bool hasSeparateInputsAndOutputs() const override { return false; }
    juce::AudioIODevice* createDevice (const juce::String&, const juce::String&) override
    {
        return fake.otherTypeOpens ? new FakeDevice (fake, false, false, kOtherDriver, kOtherType) : nullptr;
    }

private:
    FakeDriver& fake;
};

class FakeManager final : public juce::AudioDeviceManager
{
public:
    explicit FakeManager (FakeDriver& f) : fake (f) {}

    // Supply only the fixture types, preventing both enumeration and opening of real devices.
    void createAudioDeviceTypes (juce::OwnedArray<juce::AudioIODeviceType>& types) override
    {
        types.add (new FakeDeviceType (fake));
        if (fake.companionEndpoints)
            types.add (new FakeEndpointType (fake));
        if (fake.otherType)
            types.add (new FakeOtherType (fake));
    }

    FakeDeviceType& fakeType()
    {
        return *dynamic_cast<FakeDeviceType*> (getAvailableDeviceTypes().getFirst());
    }
    FakeDevice* fakeDevice() { return dynamic_cast<FakeDevice*> (getCurrentAudioDevice()); }

    /** The paired Scarlett opened from a saved state, as at app start (an explicit choice). */
    juce::String openChosen (double rate = 48000.0, int buffer = 32)
    {
        juce::XmlElement xml ("DEVICESETUP");
        xml.setAttribute ("deviceType", kDeviceType);
        xml.setAttribute ("audioOutputDeviceName", kScarlett);
        xml.setAttribute ("audioInputDeviceName", kScarlett);
        xml.setAttribute ("audioDeviceRate", rate);
        xml.setAttribute ("audioDeviceBufferSize", buffer);
        xml.setAttribute ("audioDeviceInChans", "1111111111");
        xml.setAttribute ("audioDeviceOutChans", "1001");
        return initialise (lm::kMaxDeviceChannels, 8, &xml, true);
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

/** Saving and restoring the audio device: every change saves (debounced), and the saved state
    is the running device's, also after a change the driver made on its own. */
class DeviceSettingsTest final : public juce::UnitTest
{
public:
    DeviceSettingsTest() : juce::UnitTest ("DeviceSettings", "Audio") {}

    void runTest() override
    {
        juce::ScopedJuceInitialiser_GUI events;
        const auto mask = [] (std::initializer_list<int> bits)
        {
            juce::BigInteger b;
            for (auto bit : bits)
                b.setBit (bit);
            return b;
        };
        // the paired interface opened from a saved state, as at app start (an explicit choice)
        const auto openSaved = [this] (FakeDriver& fake)
        {
            juce::String text;
            {
                FakeManager first (fake);
                expect (first.start (true, true, 48000.0, 32).isEmpty());
                text = lm::audio::deviceStateToSave (first)->toString();
            }
            auto manager = std::make_unique<FakeManager> (fake);
            const auto xml = juce::parseXML (text);
            expect (manager->initialise (lm::kMaxDeviceChannels, 8, xml.get(), false).isEmpty());
            return manager;
        };

        beginTest ("a device change (inputs 1/2 disabled, new rate and buffer) triggers a save of that state");
        {
            FakeDriver fake;
            FakeManager manager (fake);
            expect (manager.start (true, true, 48000.0, 32).isEmpty());
            int saves = 0;
            std::unique_ptr<juce::XmlElement> saved;
            lm::audio::DeviceStateSaver saver (manager, [&]
            {
                ++saves;
                saved = lm::audio::deviceStateToSave (manager);
            }, 50);
            manager.dispatchPendingMessages();
            saver.flush();
            saves = 0;

            auto setup = manager.getAudioDeviceSetup();
            setup.inputChannels = mask ({ 2, 3, 4, 5, 6, 7, 8, 9 });   // inputs 1/2 off
            setup.useDefaultInputChannels = false;
            setup.sampleRate = 96000.0;
            setup.bufferSize = 64;
            expect (manager.setAudioDeviceSetup (setup, true).isEmpty());
            manager.dispatchPendingMessages();
            expect (saver.isPending(), "the change message marks the settings dirty");
            expectEquals (saves, 0);   // debounced: not on every message
            saver.flush();             // what the settle timer does
            expectEquals (saves, 1);
            expect (! saver.isPending());
            expect (saved != nullptr);
            if (saved != nullptr)
            {
                expectEquals (saved->getDoubleAttribute ("audioDeviceRate"), 96000.0);
                expectEquals (saved->getIntAttribute ("audioDeviceBufferSize"), 64);
                expect (saved->getStringAttribute ("audioDeviceInChans") == "1111111100");
            }
        }

        beginTest ("restart restores the exact rate, buffer and enabled inputs (offline device state)");
        {
            FakeDriver fake;
            FakeManager manager (fake);
            expect (manager.start (true, true, 48000.0, 32).isEmpty());
            auto setup = manager.getAudioDeviceSetup();
            setup.inputChannels = mask ({ 2, 3, 4, 5, 6, 7, 8, 9 });
            setup.useDefaultInputChannels = false;
            setup.sampleRate = 44100.0;
            setup.bufferSize = 64;
            expect (manager.setAudioDeviceSetup (setup, true).isEmpty());
            const auto text = lm::audio::deviceStateToSave (manager)->toString();   // what settings.json keeps

            FakeManager restarted (fake);
            const auto xml = juce::parseXML (text);
            expect (xml != nullptr);
            const auto error = restarted.initialise (lm::kMaxDeviceChannels, 8, xml.get(), true);
            expect (error.isEmpty(), error);
            auto* device = restarted.getCurrentAudioDevice();
            expect (device != nullptr);
            if (device != nullptr)
            {
                expectEquals (device->getCurrentSampleRate(), 44100.0);
                expectEquals (device->getCurrentBufferSizeSamples(), 64);
                expect (device->getActiveInputChannels() == mask ({ 2, 3, 4, 5, 6, 7, 8, 9 }));
                expect (restarted.getAudioDeviceSetup().inputDeviceName == kScarlett);
            }
        }

        beginTest ("a rate or input change made by the driver (not an explicit setup) is saved too");
        {
            FakeDriver fake;
            auto owned = openSaved (fake);
            auto& manager = *owned;
            auto setup = manager.getAudioDeviceSetup();
            setup.sampleRate = 96000.0;
            setup.inputChannels = mask ({ 2 });
            setup.useDefaultInputChannels = false;
            // a driver reset / control-panel change reopens the device without updating
            // JUCE's explicit-choice XML: the old state file kept 48 kHz and all inputs
            expect (manager.setAudioDeviceSetup (setup, false).isEmpty());
            expectEquals (manager.createStateXml()->getDoubleAttribute ("audioDeviceRate"), 48000.0);
            const auto saved = lm::audio::deviceStateToSave (manager);
            expectEquals (saved->getDoubleAttribute ("audioDeviceRate"), 96000.0);
            expect (saved->getStringAttribute ("audioDeviceInChans") == "100");
            expect (saved->getStringAttribute ("audioInputDeviceName") == kScarlett);
        }

        beginTest ("a fallback device does not replace the chosen one in the saved state");
        {
            FakeDriver fake;
            auto owned = openSaved (fake);
            auto& manager = *owned;
            auto setup = manager.getAudioDeviceSetup();
            setup.inputDeviceName = kMicrophone;
            setup.outputDeviceName = kSpeakers;
            setup.inputChannels = mask ({ 0 });
            expect (manager.setAudioDeviceSetup (setup, false).isEmpty());   // not an explicit choice
            const auto saved = lm::audio::deviceStateToSave (manager);
            expect (saved->getStringAttribute ("audioInputDeviceName") == kScarlett);
            expect (saved->getStringAttribute ("audioOutputDeviceName") == kScarlett);
            expectEquals (saved->getDoubleAttribute ("audioDeviceRate"), 48000.0);
        }

        beginTest ("the state opened at app start is saved, also when it differs from the saved one");
        {
            // settings.json asked for 48 kHz; the driver runs 44.1 (it refused the change).
            // The device opens before anything listens, so its change message is dropped.
            FakeDriver fake;
            fake.rates = { 44100.0 };
            FakeManager manager (fake);
            expect (manager.openChosen (48000.0, 32).isEmpty());
            expectEquals (manager.getCurrentAudioDevice()->getCurrentSampleRate(), 44100.0);
            manager.dispatchPendingMessages();

            std::unique_ptr<juce::XmlElement> saved;
            lm::audio::DeviceStateSaver saver (manager, [&] { saved = lm::audio::deviceStateToSave (manager); }, 50);
            expect (saver.isPending(), "what opened at start is saved once it settles");
            saver.flush();
            expect (saved != nullptr);
            if (saved != nullptr)
                expectEquals (saved->getDoubleAttribute ("audioDeviceRate"), 44100.0);
        }
    }
};

DeviceSettingsTest deviceSettingsTest;

/** The chosen interface drops off and comes back (lm::audio::AudioReconnect). */
class AudioReconnectTest final : public juce::UnitTest
{
public:
    AudioReconnectTest() : juce::UnitTest ("AudioReconnect", "Audio") {}

    struct Rig
    {
        explicit Rig (FakeDriver& f) : fake (f), manager (f) {}

        void keep()
        {
            lm::audio::AudioReconnect::Hooks hooks;
            hooks.heartbeat = [this] { return fake.callbacks; };
            hooks.paused = [this] { return paused; };
            hooks.message = [this] (const juce::String& m) { messages.add (m); };
            hooks.clock = [this] { return fake.clockMs; };
            keeper = std::make_unique<lm::audio::AudioReconnect> (manager, std::move (hooks));
        }

        /** The app's debounced settings save of device changes, counting the writes. */
        void saveSettings()
        {
            saver = std::make_unique<lm::audio::DeviceStateSaver> (manager, [this] { ++saves; }, 50);
        }

        /** Run the app for `ms`: audio callbacks where the device really runs, the 30 Hz timer. */
        void run (double ms)
        {
            for (const auto end = now + ms; now < end;)
            {
                now += 33.0;
                if (auto* d = manager.fakeDevice())
                    d->pump();
                const auto before = fake.clockMs;
                keeper->tick (now);
                now += fake.clockMs - before;   // a slow open held the message thread
                blockedMs += fake.clockMs - before;
                if (saver != nullptr)
                {
                    manager.dispatchPendingMessages();
                    saver->flush();
                }
            }
        }

        /** A microphone and an interface's outputs, picked by the player as separate devices. */
        void openSplit()
        {
            Setup setup;
            setup.inputDeviceName = kMicrophone;
            setup.outputDeviceName = kScarlett;
            setup.sampleRate = 48000.0;
            setup.bufferSize = 64;
            manager.initialise (8, 8, nullptr, false);
            manager.setAudioDeviceSetup (setup, true);
        }

        /** The unit leaves the USB bus; the ASIO driver asks for a reset, which fails. */
        void unplugAsio()
        {
            fake.scarlettPresent = false;
            if (auto* d = manager.fakeDevice())
                d->driverReset();
            manager.fakeType().announce();
        }

        bool scarlettRuns()
        {
            auto* d = manager.getCurrentAudioDevice();
            return d != nullptr && d->isOpen() && d->isPlaying() && d->getName() == kScarlett;
        }

        int count (const juce::String& part) const
        {
            int n = 0;
            for (const auto& m : messages)
                n += m.contains (part) ? 1 : 0;
            return n;
        }

        bool said (const juce::String& part) const
        {
            for (const auto& m : messages)
                if (m.contains (part))
                    return true;
            return false;
        }

        juce::String savedDevice()
        {
            const auto state = lm::audio::deviceStateToSave (manager);
            return state == nullptr ? juce::String() : state->getStringAttribute ("audioOutputDeviceName");
        }

        FakeDriver& fake;
        FakeManager manager;
        std::unique_ptr<lm::audio::AudioReconnect> keeper;
        bool paused = false;
        juce::StringArray messages;
        double now = 1000.0, blockedMs = 0.0;
        std::unique_ptr<lm::audio::DeviceStateSaver> saver;
        int saves = 0;
    };

    using Status = lm::audio::AudioReconnect::Status;

    void expectSameSetup (Rig& rig, double rate, int buffer)
    {
        auto* d = rig.manager.getCurrentAudioDevice();
        expect (rig.scarlettRuns());
        if (d == nullptr)
            return;
        expectEquals (d->getCurrentSampleRate(), rate);
        expectEquals (d->getCurrentBufferSizeSamples(), buffer);
        expectEquals (d->getActiveInputChannels().countNumberOfSetBits(), kInputCount);
        expect (d->getActiveOutputChannels()[0] && d->getActiveOutputChannels()[3]);
        expectEquals (d->getActiveOutputChannels().countNumberOfSetBits(), 2);
    }

    void runTest() override
    {
        juce::ScopedJuceInitialiser_GUI events;

        beginTest ("the chosen type's only interface is unplugged and JUCE moves to another type: lost, then back, and never saved");
        {
            for (const auto atLaunch : { false, true })
            {
                FakeDriver fake;
                fake.builtIn = false;
                fake.listsAbsent = false;
                fake.otherType = true;
                fake.scarlettPresent = ! atLaunch;
                Rig rig (fake);
                rig.manager.openChosen();
                rig.keep();
                rig.saveSettings();
                rig.run (2000.0);
                if (! atLaunch)
                {
                    expect (rig.scarlettRuns());
                    fake.scarlettPresent = false;
                    rig.manager.fakeType().announce();
                }
                expectEquals (rig.manager.getCurrentAudioDeviceType(), juce::String (kOtherType), "JUCE moved by itself");
                rig.run (5000.0);
                expect (rig.keeper->status() == Status::lost);
                expectEquals (rig.keeper->lostName(), juce::String (kScarlett));
                expectEquals (rig.count (atLaunch ? "not found" : "lost"), 1);
                expectEquals (rig.savedDevice(), juce::String (kScarlett));

                fake.scarlettPresent = true;
                fake.failOpens = 2;   // not ready at once: JUCE's type switch and the attempt fail
                rig.manager.fakeType().announce();
                rig.run (1000.0);
                expect (! rig.scarlettRuns());
                const auto choice = [&] { return lm::audio::AudioReconnect::choiceOf (rig.manager.createStateXml().get()); };
                expect (choice().type == kDeviceType && choice().output == kScarlett, "the move back is no explicit choice");
                expectEquals (rig.savedDevice(), juce::String (kScarlett));
                rig.run (4000.0);
                expectEquals (rig.manager.getCurrentAudioDeviceType(), juce::String (kDeviceType));
                expectSameSetup (rig, 48000.0, 32);
                expect (rig.keeper->status() == Status::healthy);
                expectEquals (rig.count ("back"), 1);
                expect (choice().type == kDeviceType && choice().output == kScarlett);
                expectEquals (rig.savedDevice(), juce::String (kScarlett));
            }
        }

        beginTest ("another type picked in Audio Settings is left alone; a device of one that JUCE moved to by itself plays only meanwhile");
        {
            {
                FakeDriver fake;
                fake.otherType = true;
                Rig rig (fake);
                expect (rig.manager.openChosen().isEmpty());
                rig.keep();
                rig.run (1000.0);
                rig.paused = true;
                rig.run (500.0);
                rig.manager.closeAudioDevice();   // (JUCE sleeps 1.5 s on a switch with a device open)
                rig.manager.setCurrentAudioDeviceType (kOtherType, true);   // its driver does not open
                rig.paused = false;
                rig.run (70000.0);
                expect (rig.keeper->status() == Status::idle && rig.keeper->attempts() == 0 && ! rig.said ("lost"));
                expectEquals (rig.manager.getCurrentAudioDeviceType(), juce::String (kOtherType));
            }
            {
                FakeDriver fake;
                fake.builtIn = fake.listsAbsent = false;
                fake.otherType = fake.otherTypeOpens = true;
                Rig rig (fake);
                expect (rig.manager.openChosen().isEmpty());
                rig.keep();
                rig.run (1000.0);
                fake.scarlettPresent = false;
                rig.manager.fakeType().announce();
                rig.run (5000.0);
                auto* d = rig.manager.getCurrentAudioDevice();
                expect (d != nullptr && d->isPlaying() && d->getName() == kOtherDriver);
                expect (rig.keeper->status() == Status::lost && rig.keeper->attempts() == 0, "lost, and nothing to open yet");
                expectEquals (rig.count ("lost"), 1);
                expect (rig.said ("playing through"));
                expectEquals (rig.savedDevice(), juce::String (kScarlett));

                fake.scarlettPresent = true;
                fake.failOpens = 2;   // JUCE's type switch and the first attempt fail: the other device goes on playing
                rig.manager.fakeType().announce();
                rig.run (1000.0);
                d = rig.manager.getCurrentAudioDevice();
                expect (rig.keeper->attempts() > 0);
                expect (d != nullptr && d->isPlaying() && d->getName() == kOtherDriver, "the fallback plays again after a failed attempt");
                expectEquals (rig.savedDevice(), juce::String (kScarlett));
                rig.run (4000.0);
                expect (rig.scarlettRuns() && rig.keeper->status() == Status::healthy);
                expectEquals (rig.count ("back"), 1);
                expectEquals (rig.savedDevice(), juce::String (kScarlett));
            }
        }

        beginTest ("no retries while the interface is healthy");
        {
            FakeDriver fake;
            Rig rig (fake);
            expect (rig.manager.openChosen().isEmpty());
            rig.keep();
            const auto opens = fake.scarlettOpens;
            auto* device = rig.manager.getCurrentAudioDevice();
            rig.run (10 * 60 * 1000.0);
            expect (rig.keeper->status() == Status::healthy);
            expectEquals (rig.keeper->attempts(), 0);
            expectEquals (fake.scarlettOpens, opens);
            expect (rig.manager.getCurrentAudioDevice() == device, "the running device is left alone");
            expect (rig.messages.isEmpty());
        }

        beginTest ("an unplugged ASIO unit (its driver reset fails) is reopened with the same setup when it returns");
        {
            FakeDriver fake;
            Rig rig (fake);
            expect (rig.manager.openChosen (48000.0, 32).isEmpty());
            rig.keep();
            rig.run (2000.0);
            rig.unplugAsio();
            expect (! rig.manager.getCurrentAudioDevice()->isOpen() && rig.manager.getCurrentAudioDevice()->isPlaying(),
                    "the reset left a device that is not open but 'playing'");
            rig.run (5000.0);
            expect (rig.keeper->status() == Status::lost);
            expect (rig.said ("Audio interface lost: Scarlett Test USB"));
            expect (rig.keeper->lostName() == kScarlett);
            expect (rig.keeper->attempts() >= 1);
            expect (rig.savedDevice() == kScarlett, "the saved choice stays the Scarlett");

            fake.scarlettPresent = true;
            rig.run (2500.0);
            expect (rig.keeper->status() == Status::healthy);
            expect (rig.said ("Audio interface back: Scarlett Test USB"));
            expectSameSetup (rig, 48000.0, 32);
            const auto opens = fake.scarlettOpens;
            rig.run (60000.0);
            expectEquals (fake.scarlettOpens, opens, "healthy again: no more attempts");
        }

        beginTest ("a long absence keeps retrying, slowly while the interface's endpoints are gone, at once when they return");
        {
            FakeDriver fake;
            fake.companionEndpoints = true;
            Rig rig (fake);
            expect (rig.manager.openChosen().isEmpty());
            rig.keep();
            rig.run (2000.0);
            rig.unplugAsio();
            rig.run (30 * 60 * 1000.0);
            const auto attempts = rig.keeper->attempts();
            expect (attempts >= 5 && attempts <= 9, "about one blind retry per 5 min (an endpoint arriving tries at once): " + juce::String (attempts));
            expect (rig.keeper->status() == Status::lost);

            fake.scarlettPresent = true;   // its Windows Audio endpoints come back with it
            rig.run (300.0);
            expect (rig.keeper->status() == Status::healthy, "reopened on the endpoints' arrival");
            expectSameSetup (rig, 48000.0, 32);
        }

        beginTest ("without other endpoints to watch, an absent unit is retried every 2 s for a minute, then every 15 s, indefinitely");
        {
            FakeDriver fake;
            Rig rig (fake);
            expect (rig.manager.openChosen().isEmpty());
            rig.keep();
            rig.run (2000.0);
            rig.unplugAsio();
            rig.run (20 * 60 * 1000.0);
            const auto attempts = rig.keeper->attempts();
            expect (attempts >= 90 && attempts <= 120, juce::String (attempts));
            fake.scarlettPresent = true;
            rig.run (16000.0);
            expectSameSetup (rig, 48000.0, 32);
        }

        beginTest ("a driver reset that fails while the unit is there is retried");
        {
            FakeDriver fake;
            Rig rig (fake);
            expect (rig.manager.openChosen().isEmpty());
            rig.keep();
            rig.run (2000.0);
            fake.failOpens = 1;
            rig.manager.fakeDevice()->driverReset();
            rig.manager.fakeType().announce();
            expect (! rig.manager.getCurrentAudioDevice()->isOpen());
            rig.run (2000.0);
            expect (rig.keeper->status() == Status::healthy);
            expectEquals (rig.keeper->attempts(), 1);
            expectSameSetup (rig, 48000.0, 32);
        }

        beginTest ("a device left open whose callbacks stopped is reopened");
        {
            FakeDriver fake;
            Rig rig (fake);
            expect (rig.manager.openChosen().isEmpty());
            rig.keep();
            rig.run (2000.0);
            auto* stalled = rig.manager.fakeDevice();
            stalled->dead = true;
            rig.run (1500.0);
            expect (rig.keeper->status() == Status::healthy, "a short gap is not a loss");
            expectEquals (rig.keeper->attempts(), 0);
            rig.run (2500.0);   // lost at 2 s without callbacks, the first attempt a second later
            expect (rig.said ("lost"));
            expectEquals (rig.keeper->attempts(), 1);
            expect (rig.keeper->status() == Status::healthy);
            expect (rig.said ("back"));
            expect (rig.manager.fakeDevice() != nullptr && ! rig.manager.fakeDevice()->dead, "a fresh device object");
            expectSameSetup (rig, 48000.0, 32);
        }

        beginTest ("the player picking another device (or none) while it is lost wins");
        {
            FakeDriver fake;
            Rig rig (fake);
            expect (rig.manager.openChosen().isEmpty());
            rig.keep();
            rig.run (2000.0);
            rig.unplugAsio();
            rig.run (3000.0);

            rig.paused = true;   // Audio Settings open
            Setup speakers;
            speakers.inputDeviceName = kMicrophone;
            speakers.outputDeviceName = kSpeakers;
            expect (rig.manager.setAudioDeviceSetup (speakers, true).isEmpty());
            const auto attempts = rig.keeper->attempts();
            rig.run (5000.0);
            expectEquals (rig.keeper->attempts(), attempts, "nothing reconnects while Audio Settings is open");
            rig.paused = false;
            fake.scarlettPresent = true;
            rig.run (10000.0);
            expectEquals (rig.keeper->attempts(), attempts);
            expect (rig.keeper->status() == Status::healthy);
            expect (rig.manager.getCurrentAudioDevice()->getName() == kSpeakers);
            expect (rig.savedDevice() == kSpeakers);

            Setup none;
            expect (rig.manager.setAudioDeviceSetup (none, true).isEmpty());
            rig.run (10000.0);
            expect (rig.keeper->status() == Status::idle);
            expect (rig.manager.getCurrentAudioDevice() == nullptr);
            expectEquals (rig.keeper->attempts(), attempts);
        }

        beginTest ("nothing reconnects while Audio Settings or a driver panel is open");
        {
            FakeDriver fake;
            Rig rig (fake);
            expect (rig.manager.openChosen().isEmpty());
            rig.keep();
            rig.run (2000.0);
            rig.paused = true;
            rig.unplugAsio();
            fake.scarlettPresent = true;
            rig.run (10000.0);
            expectEquals (rig.keeper->attempts(), 0);
            expect (! rig.scarlettRuns());
            rig.paused = false;
            rig.run (2500.0);
            expectSameSetup (rig, 48000.0, 32);
        }

        beginTest ("a Windows Audio fallback is not saved and the chosen interface is restored when it returns");
        {
            FakeDriver fake;
            fake.listsAbsent = false;   // Windows Audio drops the unplugged endpoint from its list
            Rig rig (fake);
            expect (rig.manager.openChosen (48000.0, 32).isEmpty());
            rig.keep();
            rig.run (2000.0);
            fake.scarlettPresent = false;
            rig.manager.fakeType().announce();   // JUCE closes it and opens the default device
            expect (rig.manager.getCurrentAudioDevice() != nullptr
                    && rig.manager.getCurrentAudioDevice()->getName() == kSpeakers);
            rig.run (20000.0);
            expect (rig.keeper->status() == Status::lost);
            expect (rig.said ("meanwhile"));
            expectEquals (rig.keeper->attempts(), 0, "not listed: nothing to open, the fallback keeps playing");
            expect (rig.manager.getCurrentAudioDevice()->getName() == kSpeakers);
            expect (rig.savedDevice() == kScarlett, "the fallback is never saved");
            const auto saved = lm::audio::deviceStateToSave (rig.manager);
            expectEquals (saved->getDoubleAttribute ("audioDeviceRate"), 48000.0);

            fake.scarlettPresent = true;
            rig.manager.fakeType().announce();   // JUCE keeps the fallback (it is still there)
            rig.run (500.0);
            expectEquals (rig.keeper->attempts(), 1);
            expectSameSetup (rig, 48000.0, 32);
            expect (rig.savedDevice() == kScarlett);
        }

        beginTest ("the rate and buffer that ran are restored, not the saved or a preferred one");
        {
            FakeDriver fake;
            Rig rig (fake);
            expect (rig.manager.openChosen (48000.0, 32).isEmpty());
            auto setup = rig.manager.getAudioDeviceSetup();
            setup.sampleRate = 44100.0;   // changed from the driver's control panel (not an explicit choice)
            setup.bufferSize = 64;
            expect (rig.manager.setAudioDeviceSetup (setup, false).isEmpty());
            expectEquals (rig.manager.createStateXml()->getDoubleAttribute ("audioDeviceRate"), 48000.0);
            rig.keep();
            rig.run (2000.0);
            rig.unplugAsio();
            rig.run (3000.0);
            fake.scarlettPresent = true;
            rig.run (2500.0);
            expectSameSetup (rig, 44100.0, 64);
        }

        beginTest ("an interface absent at app start connects when it is plugged in");
        {
            FakeDriver fake;
            fake.scarlettPresent = false;
            Rig rig (fake);
            rig.manager.openChosen (48000.0, 32);   // fails; JUCE opens the default device
            expect (! rig.scarlettRuns());
            rig.keep();
            rig.run (5000.0);
            expect (rig.keeper->status() == Status::lost);
            expect (rig.said ("Audio interface not found: Scarlett Test USB"));
            expect (rig.savedDevice() == kScarlett);
            fake.scarlettPresent = true;
            rig.run (2500.0);
            expectSameSetup (rig, 48000.0, 32);
            expect (rig.said ("back"));
        }

        beginTest ("an absent ASIO unit whose open holds the message thread 3 s is retried rarely (about 3 % of the time)");
        {
            for (const auto companions : { false, true })
            {
                FakeDriver fake;
                fake.absentOpenMs = 3000.0;
                fake.companionEndpoints = companions;
                Rig rig (fake);
                expect (rig.manager.openChosen().isEmpty());
                rig.keep();
                rig.run (2000.0);
                rig.unplugAsio();
                const auto start = rig.now;
                rig.blockedMs = 0.0;
                rig.run (30 * 60 * 1000.0);
                const auto share = rig.blockedMs / (rig.now - start);
                expect (share < (companions ? 0.015 : 0.04), "blocked " + juce::String (share * 100.0, 1) + " % of the time");
                expect (rig.keeper->attempts() >= 1);
                expect (rig.keeper->status() == Status::lost);

                fake.scarlettPresent = true;   // with endpoints to watch it returns at once, else at the next slow retry
                rig.run (companions ? 500.0 : 100000.0);
                expectSameSetup (rig, 48000.0, 32);
            }
        }

        beginTest ("a pick in Audio Settings that fails to open does not bring the former interface back");
        {
            FakeDriver fake;
            Rig rig (fake);
            expect (rig.manager.openChosen().isEmpty());
            rig.keep();
            rig.run (2000.0);

            rig.paused = true;   // Audio Settings open: the player picks the built-in device, which fails
            fake.failOthers = true;
            Setup builtIn;
            builtIn.inputDeviceName = kMicrophone;
            builtIn.outputDeviceName = kSpeakers;
            expect (rig.manager.setAudioDeviceSetup (builtIn, true).isNotEmpty());
            expect (rig.manager.getCurrentAudioDevice() == nullptr);
            expect (lm::audio::AudioReconnect::choiceOf (rig.manager.createStateXml().get()).output == kScarlett,
                    "JUCE keeps the former explicit choice");
            rig.run (1000.0);
            rig.paused = false;
            const auto opens = fake.scarlettOpens;
            rig.run (20000.0);
            expectEquals (rig.keeper->attempts(), 0);
            expectEquals (fake.scarlettOpens, opens, "the Scarlett the player left stays closed");
            expect (rig.manager.getCurrentAudioDevice() == nullptr);
            expect (rig.keeper->status() == Status::idle);
            expect (rig.said ("did not open"));

            // picking the Scarlett again: it runs, and a later drop reconnects as before
            rig.paused = true;
            Setup scarlett = builtIn;
            scarlett.inputDeviceName = scarlett.outputDeviceName = kScarlett;
            scarlett.sampleRate = 48000.0;
            scarlett.bufferSize = 32;
            expect (rig.manager.setAudioDeviceSetup (scarlett, true).isEmpty());
            rig.paused = false;
            rig.run (2000.0);
            expect (rig.keeper->status() == Status::healthy);
            rig.unplugAsio();
            rig.run (3000.0);
            expect (rig.keeper->status() == Status::lost);
            fake.scarlettPresent = true;
            rig.run (2500.0);
            expect (rig.scarlettRuns());
        }

        beginTest ("failed retries while the interface is away write the settings once, not on every attempt");
        {
            FakeDriver fake;
            Rig rig (fake);
            expect (rig.manager.openChosen().isEmpty());
            rig.keep();
            rig.saveSettings();
            rig.run (2000.0);
            const auto atStart = rig.saves;
            expectEquals (atStart, 1, "what opened at start is saved");
            rig.unplugAsio();
            rig.run (60000.0);
            expect (rig.keeper->attempts() >= 20);
            expect (rig.saves - atStart <= 1, "saves while away: " + juce::String (rig.saves - atStart));
            expect (rig.savedDevice() == kScarlett);
            fake.scarlettPresent = true;
            rig.run (2500.0);
            expect (rig.scarlettRuns());
        }

        beginTest ("an interface that reopens but stays silent is not back: no announcements, paced retries");
        {
            FakeDriver fake;
            Rig rig (fake);
            expect (rig.manager.openChosen().isEmpty());
            rig.keep();
            rig.run (2000.0);
            fake.silent = true;                    // every open from now on succeeds and delivers nothing
            rig.manager.fakeDevice()->dead = true;
            rig.run (10.0 * 60000.0);
            expect (rig.keeper->status() == Status::lost);
            expectEquals (rig.count ("lost"), 1);
            expectEquals (rig.count ("back"), 0, "nothing arrived: it is not back");
            // a minute of quick retries, then one every 15 s
            const auto attempts = rig.keeper->attempts();
            expect (attempts >= 50 && attempts <= 70, juce::String (attempts));

            fake.silent = false;
            rig.run (16000.0);
            expect (rig.keeper->status() == Status::healthy);
            expectEquals (rig.count ("back"), 1);
            expectSameSetup (rig, 48000.0, 32);
            const auto after = rig.keeper->attempts();
            rig.run (60000.0);
            expectEquals (rig.keeper->attempts(), after);
        }

        beginTest ("opening Audio Settings while a stalled interface is lost does not bring it back");
        {
            FakeDriver fake;
            Rig rig (fake);
            expect (rig.manager.openChosen().isEmpty());
            rig.keep();
            rig.run (2000.0);
            rig.manager.fakeDevice()->dead = true;
            for (int i = 0; i < 100 && rig.keeper->status() != Status::lost; ++i)
                rig.run (33.0);
            expect (rig.keeper->status() == Status::lost);
            rig.paused = true;
            rig.run (5000.0);
            expectEquals (rig.count ("back"), 0);
            expect (rig.keeper->status() == Status::lost);
            rig.paused = false;
            rig.run (4000.0);
            expectEquals (rig.count ("back"), 1);
            expectEquals (rig.count ("lost"), 1);
        }

        beginTest ("a silent interface whose open holds the message thread keeps the slow-open backoff");
        {
            FakeDriver fake;
            Rig rig (fake);
            expect (rig.manager.openChosen().isEmpty());
            rig.keep();
            rig.run (2000.0);
            fake.silent = true;
            fake.presentOpenMs = 3000.0;
            rig.manager.fakeDevice()->dead = true;
            const auto start = rig.now;
            rig.run (30 * 60 * 1000.0);
            const auto share = rig.blockedMs / (rig.now - start);
            expect (share < 0.04, "blocked " + juce::String (share * 100.0, 1) + " % of the time");
            expectEquals (rig.count ("back"), 0);

            // and it has the time its open took to prove itself: the first callbacks count
            fake.silent = false;
            rig.run (100000.0);
            expect (rig.keeper->status() == Status::healthy);
            expectEquals (rig.count ("back"), 1);
        }

        beginTest ("separate input and output devices restarting (JUCE's combined device, about 100 ms) are not a loss");
        {
            FakeDriver fake;
            Rig rig (fake);
            rig.openSplit();
            rig.keep();
            rig.run (2000.0);
            for (int i = 0; i < 20; ++i)   // whatever the phase of the check
            {
                auto* device = rig.manager.fakeDevice();
                device->combinerCloses();
                rig.run (300.0 + i);
                device->combinerRestarts();
                rig.run (1000.0);
                expect (rig.manager.fakeDevice() == device);
            }
            expectEquals (rig.keeper->attempts(), 0);
            expect (rig.messages.isEmpty(), rig.messages.joinIntoString (" | "));
            expect (rig.keeper->status() == Status::healthy);

            rig.manager.fakeDevice()->combinerCloses();   // it never restarts: a loss
            rig.run (900.0);
            expect (rig.keeper->status() == Status::lost);
        }

        beginTest ("unplugging one of two devices names that one");
        {
            for (const auto microphone : { true, false })
            {
                FakeDriver fake;
                fake.listsAbsent = false;
                Rig rig (fake);
                rig.openSplit();
                rig.keep();
                rig.run (2000.0);
                (microphone ? fake.microphonePresent : fake.scarlettPresent) = false;
                rig.manager.fakeDevice()->close();
                rig.run (3000.0);
                const juce::String gone = microphone ? kMicrophone : kScarlett;
                expect (rig.keeper->status() == Status::lost);
                expect (rig.keeper->lostName() == gone, rig.keeper->lostName());
                expect (rig.said ("Audio interface lost: " + gone), rig.messages.joinIntoString (" | "));
                fake.microphonePresent = fake.scarlettPresent = true;
                rig.run (3000.0);
                expect (rig.keeper->status() == Status::healthy);
                expect (rig.said ("Audio interface back: " + gone), rig.messages.joinIntoString (" | "));
            }
        }
    }
};

AudioReconnectTest audioReconnectTest;

/** The MIDI inputs stay out of the audio device's choice: JUCE writes its "explicit choice" anew
    from whatever runs whenever its AudioDeviceManager opens or closes a MIDI input. */
class MidiInputPortsTest final : public juce::UnitTest
{
public:
    MidiInputPortsTest() : juce::UnitTest ("MidiInputPorts", "Audio") {}

    static constexpr auto kKeys = "LoopMind Test Keys";

    static juce::MidiDeviceInfo keysPort()
    {
        for (const auto& d : juce::MidiInput::getAvailableDevices())
            if (d.name == kKeys)
                return d;
        return {};
    }
    /** Every input of this machine counts as seen and unwanted: only the test's port is opened. */
    static juce::StringArray everyPort()
    {
        juce::StringArray names;
        for (const auto& d : juce::MidiInput::getAvailableDevices())
            names.add (d.name);
        return names;
    }

    struct Player
    {
        explicit Player (FakeDriver& f) : fake (f), manager (f) {}
        void keep()
        {
            lm::audio::AudioReconnect::Hooks hooks;
            hooks.heartbeat = [this] { return fake.callbacks; };
            keeper = std::make_unique<lm::audio::AudioReconnect> (manager, std::move (hooks));
        }
        void run (double ms)
        {
            for (const auto end = now + ms; now < end;)
            {
                now += 33.0;
                if (auto* d = manager.fakeDevice())
                    d->pump();
                keeper->tick (now);
                manager.dispatchPendingMessages();
            }
        }
        juce::String saved()
        {
            const auto xml = lm::audio::deviceStateToSave (manager);
            return xml != nullptr ? xml->getStringAttribute ("audioOutputDeviceName") : juce::String();
        }
        bool scarlettRuns()
        {
            auto* d = manager.getCurrentAudioDevice();
            return d != nullptr && d->isOpen() && d->getName() == kScarlett;
        }
        FakeDriver& fake;
        FakeManager manager;
        std::unique_ptr<lm::audio::AudioReconnect> keeper;
        double now = 1000.0;
    };

    /** settings.json as LoopMind 5.0 wrote it: the device state lists the enabled MIDI inputs. */
    static juce::String stateOf5 (const juce::MidiDeviceInfo& port)
    {
        juce::XmlElement xml ("DEVICESETUP");
        xml.setAttribute ("deviceType", kDeviceType);
        xml.setAttribute ("audioOutputDeviceName", kScarlett);
        xml.setAttribute ("audioInputDeviceName", kScarlett);
        xml.setAttribute ("audioDeviceRate", 48000.0);
        xml.setAttribute ("audioDeviceBufferSize", 32);
        xml.setAttribute ("audioDeviceInChans", "1111111111");
        xml.setAttribute ("audioDeviceOutChans", "1001");
        auto* child = xml.createNewChildElement ("MIDIINPUT");
        child->setAttribute ("name", port.name);
        child->setAttribute ("identifier", port.identifier);
        return xml.toString();
    }

    /** Through a settings file, as the app starts. */
    static lm::AppSettings reload (const lm::AppSettings& settings)
    {
        juce::TemporaryFile file (".json");
        settings.save (file.getFile());
        lm::AppSettings loaded;
        loaded.load (file.getFile());
        return loaded;
    }

    void runTest() override
    {
        juce::ScopedJuceInitialiser_GUI events;

        beginTest ("settings of 5.0: the MIDI inputs leave the audio state; an enabled one is kept, one turned off stays off");
        {
            lm::AppSettings old;
            old.audioDeviceState = stateOf5 ({ "Keys A", "id-a" });
            auto loaded = reload (old);   // before LoopMind listed its MIDI inputs itself
            expect (loaded.wantedMidiInputs == juce::StringArray ("Keys A"));
            const auto xml = juce::parseXML (loaded.audioDeviceState);
            expect (xml != nullptr && xml->getChildByName ("MIDIINPUT") == nullptr);
            expect (xml != nullptr && xml->getStringAttribute ("audioOutputDeviceName") == kScarlett
                    && xml->getIntAttribute ("audioDeviceBufferSize") == 32);

            old.knownMidiInputs = { "Keys A", "Keys B" };
            old.wantedMidiInputs = { "Keys B" };   // Keys A was turned off while it was unplugged
            loaded = reload (old);
            expect (loaded.wantedMidiInputs == juce::StringArray ("Keys B"));

            old.wantedMidiInputs = { "Keys B", "Keys A" };
            loaded = reload (reload (old));
            expect (loaded.wantedMidiInputs == old.wantedMidiInputs);
        }

        const auto port = lmtest::VirtualMidiPort::create (kKeys);
        if (port != nullptr && keysPort().identifier.isEmpty())
            port->settle();   // JUCE listed the inputs before this one existed
        if (port != nullptr)
            port->hide();
        if (port == nullptr || keysPort().identifier.isEmpty())
        {
            logMessage ("(no MIDI port to test with on this system: the tests with an open MIDI input are skipped)");
            return;
        }

        beginTest ("unplugging the interface with a MIDI input enabled: the fallback is not the choice, the interface returns");
        {
            for (const auto fromSettings : { false, true })   // enabled this session, or in 5.0's saved state
            {
                FakeDriver fake;
                fake.listsAbsent = false;
                Player p (fake);
                lm::AppSettings settings;
                settings.audioDeviceState = stateOf5 (fromSettings ? keysPort() : juce::MidiDeviceInfo ("Absent Keys", "absent"));
                settings.knownMidiInputs = everyPort();
                settings.wantedMidiInputs = { kKeys };
                settings = reload (settings);
                const auto xml = juce::parseXML (settings.audioDeviceState);
                expect (p.manager.initialise (lm::kMaxDeviceChannels, 8, xml.get(), true).isEmpty());
                lmtest::Rig rig;
                lm::MidiInputRouter router (*rig.engine);
                router.start (settings.wantedMidiInputs, false, settings.knownMidiInputs);
                expect (router.getConnectedNames() == juce::StringArray (kKeys));
                p.keep();
                p.run (2000.0);

                fake.scarlettPresent = false;
                p.manager.fakeType().announce();
                expect (p.manager.getCurrentAudioDevice() != nullptr && ! p.scarlettRuns(), "JUCE plays the default device");
                p.run (3000.0);
                expectEquals (p.saved(), juce::String (kScarlett), "the fallback is never saved");
                expect (p.keeper->lostName() == kScarlett);
                expect (router.getConnectedNames() == juce::StringArray (kKeys), "the MIDI input stays open");

                fake.scarlettPresent = true;
                p.manager.fakeType().announce();
                p.run (2000.0);
                expect (p.scarlettRuns());
                expectEquals (p.saved(), juce::String (kScarlett));
            }
        }

        beginTest ("the interface missing at launch with a MIDI input enabled: still the choice, it connects when plugged in");
        {
            FakeDriver fake;
            fake.listsAbsent = false;
            fake.scarlettPresent = false;
            Player p (fake);
            lm::AppSettings settings;
            settings.audioDeviceState = stateOf5 (keysPort());
            settings.knownMidiInputs = everyPort();
            settings.wantedMidiInputs = { kKeys };
            settings = reload (settings);
            const auto xml = juce::parseXML (settings.audioDeviceState);
            p.manager.initialise (lm::kMaxDeviceChannels, 8, xml.get(), true);
            lmtest::Rig rig;
            lm::MidiInputRouter router (*rig.engine);
            router.start (settings.wantedMidiInputs, false, settings.knownMidiInputs);
            p.keep();
            p.run (3000.0);
            expectEquals (p.saved(), juce::String (kScarlett));
            expect (p.keeper->lostName() == kScarlett);
            fake.scarlettPresent = true;
            p.manager.fakeType().announce();
            p.run (2000.0);
            expect (p.scarlettRuns());
        }

        beginTest ("the MIDI input plays, is turned off and on, and both are remembered");
        {
            FakeDriver fake;
            Player p (fake);
            expect (p.manager.openChosen().isEmpty());
            lmtest::Rig rig;
            lm::MidiInputRouter router (*rig.engine);
            int saves = 0;
            router.onWantedChanged = [&saves] { ++saves; };
            router.start ({ kKeys }, false, everyPort());
            const auto id = lm::midiDeviceId (lm::MidiDevices::groupKey (kKeys));
            rig.engine->keyboardHub().attachDevice (id, lm::KeyboardLayouts::kGeneric);
            auto* instrument = new lmtest::SignalInstrument (0.0f);
            rig.engine->setTrackInstrument (0, std::unique_ptr<lm::Instrument> (instrument));
            rig.run (4096);
            const auto notes = [&] { return instrument->noteOnCount(); };
            const auto strike = [&]
            {
                const uint8_t on[] { 0x90, 60, 100 }, off[] { 0x80, 60, 0 };
                const auto before = notes();
                port->send (on, 3);
                for (int i = 0; i < 100 && notes() == before; ++i)
                {
                    juce::Thread::sleep (5);
                    rig.block (64);
                }
                port->send (off, 3);
                return notes() != before;
            };
            expect (strike(), "a note reaches the engine");

            const auto group = lm::MidiDevices::groupKey (kKeys);
            router.setGroupEnabled (group, false);
            expect (! router.getWantedNames().contains (kKeys) && router.getConnectedNames().isEmpty());
            expect (! strike(), "turned off");
            router.setGroupEnabled (group, true);
            expect (router.getWantedNames().contains (kKeys));
            expect (strike(), "turned on again");
            expect (saves >= 2);
        }

        beginTest ("turned off and on, or gone, while it plays: a message being delivered finishes first");
        {
            lmtest::Rig rig;
            auto router = std::make_unique<lm::MidiInputRouter> (*rig.engine);
            router->start ({ kKeys }, false, everyPort());
            const auto group = lm::MidiDevices::groupKey (kKeys);

            std::atomic<bool> done { false };
            std::atomic<int> sent { 0 };
            std::thread player ([&]
            {
                for (int i = 0; ! done; ++i)
                {
                    const uint8_t note[] { (uint8_t) (i % 2 == 0 ? 0x90 : 0x80), (uint8_t) (36 + i / 2 % 48), 100 };
                    port->send (note, 3);
                    sent.fetch_add (1);
                }
            });
            const auto playOn = [&]
            {
                for (const auto from = sent.load(); sent.load() < from + 20;)
                    juce::Thread::yield();
            };
            for (int i = 0; i < 100; ++i)
            {
                router->setGroupEnabled (group, true);
                playOn();
                router->setGroupEnabled (group, false);
            }
            expect (router->getConnectedNames().isEmpty());
            router->setGroupEnabled (group, true);
            playOn();
            expect (router->getConnectedNames() == juce::StringArray (kKeys));
            router.reset();   // the app quits while someone plays
            done = true;
            player.join();
        }
    }
};

MidiInputPortsTest midiInputPortsTest;

/** A device at another sample rate converts the clips (MainComponent::convertClipsAfterRateChange). */
class ClipRateChangeTest final : public juce::UnitTest
{
public:
    ClipRateChangeTest() : juce::UnitTest ("ClipRateChange", "Audio") {}

    void runTest() override
    {
        struct Session
        {
            explicit Session (double rate) : rig (rate) {}
            void device (double rate)   // as MainComponent::audioDeviceAboutToStart
            {
                const auto old = engine.getSampleRate();
                engine.audioStopped();
                engine.prepare (rate, 4096, rig.numIn, rig.numOut);
                lm::ProjectIO::deviceRateChanged (engine, old);
            }
            std::optional<double> tick()   // MainComponent's timer
            {
                juce::String error;
                const auto from = lm::ProjectIO::convertClips (engine, info, error);
                failed = failed || error.isNotEmpty();
                return from;
            }
            void callbacks (int n = 4)
            {
                for (int i = 0; i < n; ++i)
                {
                    rig.block (512);
                    tick();
                }
            }
            bool install (int track, int length)
            {
                const std::vector<float> audio ((size_t) length, 0.25f);
                const float* data[] { audio.data() };
                return engine.installClip (track, 0, data, 1, length);
            }
            double seconds (int track) const { return (double) rig.length (track, 0) / engine.getSampleRate(); }
            lmtest::Rig rig;
            lm::Engine& engine { *rig.engine };
            lm::ProjectInfo info;
            bool failed = false;
        };
        struct Folder
        {
            Folder() { dir.createDirectory(); }
            ~Folder() { dir.deleteRecursively(); }
            juce::File dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                 .getChildFile ("LoopMindClipRate" + juce::String::toHexString (juce::Random::getSystemRandom().nextInt64()));
        };
        const auto oneSecond = [this] (double seconds, const juce::String& what) { expectWithinAbsoluteError (seconds, 1.0, 1.0e-4, what); };

        beginTest ("a clip that arrives while a fallback runs at another rate is converted with the others when the interface returns");
        {
            Session s (44100.0);
            expect (s.install (0, 44100));
            s.callbacks();
            s.device (48000.0);      // unplugged: the fallback runs at 48 kHz
            s.callbacks();
            oneSecond (s.seconds (0), "converted to the fallback's rate at once");
            expect (s.install (1, 48000));    // a one-second loop imported meanwhile
            s.callbacks();
            s.device (44100.0);      // back
            s.callbacks();
            oneSecond (s.seconds (0), "first clip");
            oneSecond (s.seconds (1), "clip of the fallback's time");
            expect (! s.failed);
        }

        beginTest ("a device at another rate that stays silent: a save is complete, at the clips' rate");
        {
            Folder folder;
            Session s (44100.0);
            expect (s.install (0, 44100));
            s.callbacks();
            s.device (48000.0);
            for (int i = 0; i < 20; ++i)
                expect (! s.tick(), "no conversion without callbacks");
            juce::String error;
            expect (lm::ProjectIO::save (s.engine, s.info, folder.dir, error), error);
            Session opened (48000.0);
            expect (lm::ProjectIO::load (opened.engine, opened.info, folder.dir, error), error);
            opened.callbacks();
            oneSecond (opened.seconds (0), "saved at the rate its clips are at");

            s.callbacks();   // the device wakes up
            oneSecond (s.seconds (0), "converted");
            expect (lm::ProjectIO::save (s.engine, s.info, folder.dir, error), error);
        }

        beginTest ("an import while the device is silent ends at the right rate, whichever device comes next");
        {
            Folder folder;
            folder.dir.createDirectory();
            const auto file = folder.dir.getChildFile ("second.wav");
            const std::vector<float> audio (48000, 0.25f);
            const float* data[] { audio.data() };
            juce::String error;
            expect (lm::ProjectIO::writeWav (file, data, 1, 48000, 48000.0, error), error);
            for (const auto next : { 48000.0, 44100.0, 96000.0 })
            {
                Session s (44100.0);
                expect (s.install (0, 44100));
                s.callbacks();
                s.device (48000.0);
                expect (lm::ProjectIO::importClip (s.engine, 1, 0, file, error, nullptr), error);
                s.tick();
                if (next != 48000.0)
                    s.device (next);
                s.callbacks();
                oneSecond (s.seconds (0), "the clip of before, then " + juce::String (next));
                oneSecond (s.seconds (1), "the import, then " + juce::String (next));
            }
            // into an empty session, not yet in its slot when the device changes
            Session s (44100.0);
            expect (lm::ProjectIO::importClip (s.engine, 1, 0, file, error, nullptr), error);
            s.device (48000.0);
            s.callbacks();
            oneSecond (s.seconds (1), "imported into an empty session");
        }

        beginTest ("a clip installed just before the conversion is converted with the others");
        {
            Session s (44100.0);
            expect (s.install (0, 44100));
            s.callbacks();
            s.device (48000.0);
            s.rig.block (512);
            s.rig.block (512);
            expect (s.install (1, 44100));
            s.callbacks();
            oneSecond (s.seconds (0), "first clip");
            oneSecond (s.seconds (1), "late clip");
        }

        beginTest ("a press while the device is silent records nothing before the conversion and does not hold it up");
        {
            Session s (44100.0);
            expect (s.install (0, 44100));
            s.callbacks();
            s.device (48000.0);
            s.rig.cycle (1, 0);
            s.rig.cycle (0, 0);
            s.callbacks (8);
            expect (! s.engine.clipRateChange.pending());
            oneSecond (s.seconds (0), "converted");
            expect (s.rig.state (1, 0) == lm::ClipState::Empty);
            s.rig.cycle (1, 0);
            s.callbacks (2);
            expect (s.rig.state (1, 0) == lm::ClipState::Recording, "recording works again");
        }

        beginTest ("a save right after the conversion waits for the converted clips");
        {
            Folder folder;
            Session s (44100.0);
            expect (s.install (0, 44100));
            s.callbacks();
            s.device (48000.0);
            s.rig.block (512);
            s.rig.block (512);
            expect (s.tick() == std::optional<double> (44100.0));
            juce::String error;
            expect (! lm::ProjectIO::save (s.engine, s.info, folder.dir, error), "the slots still hold the old ones");
            s.callbacks();
            expect (lm::ProjectIO::save (s.engine, s.info, folder.dir, error), error);
        }

        beginTest ("a loop copied at another rate is not pasted; copied song items are rescaled once");
        {
            Session s (44100.0);
            expect (s.install (0, 44100));
            s.callbacks();
            lm::LoopStacks::Clipboard copied;
            juce::String error;
            expect (lm::LoopStacks::copyLoop (s.engine, s.info, 0, 0, copied, error), error);
            s.device (48000.0);
            s.callbacks();
            expect (! lm::LoopStacks::pasteLoop (s.engine, s.info, copied, 1, 0, error) && error.contains ("sample rate"), error);
            s.callbacks();
            expect (s.rig.state (1, 0) == lm::ClipState::Empty);
            expect (lm::LoopStacks::copyLoop (s.engine, s.info, 0, 0, copied, error)
                    && lm::LoopStacks::pasteLoop (s.engine, s.info, copied, 1, 0, error), error);
            s.callbacks();
            oneSecond (s.seconds (1), "copied again");

            auto take = std::make_shared<lm::SongTake>();
            take->channels.assign (1, std::vector<float> (44100, 0.25f));
            lm::SongItem item;
            item.take = take;
            item.start = 22050;
            item.length = 44100;
            lm::SongClipboard items { { item, item }, 44100.0 };
            for (int i = 0; i < 2; ++i)
            {
                const auto& at = items.at (48000.0);
                expect (at[0].start == 24000 && at[0].length == 48000 && at[0].take->length() == 48000);
                expect (at[0].take == at[1].take, "one take stays one take");
            }
            expectEquals ((int) take->length(), 44100, "the song's own take is untouched");
        }

        beginTest ("a rate change is due after the stop applied, until it is converted; a new or opened project is not converted");
        {
            lm::audio::ClipRateChange change;
            expect (! change.due (48000.0, 100, false));
            change.changed (44100.0, 10);
            expect (! change.due (48000.0, 11, false), "the stop may not have applied yet");
            expect (! change.due (48000.0, 20, true), "the transport still runs");
            change.changed (48000.0, 20);   // 96 kHz before any conversion: the clips are at 44.1 kHz
            expect (change.due (96000.0, 22, false) == std::optional<double> (44100.0) && change.pending());
            change.clear();
            expect (! change.pending() && ! change.due (96000.0, 30, false));

            change.changed (44100.0, 40);
            change.changed (48000.0, 41);   // back at the clips' rate within two callbacks
            expect (! change.due (44100.0, 50, false));
            expect (! change.pending());

            change.changed (44100.0, 60);
            change.clear();                 // New project, or one opened (at the device's rate)
            expect (! change.due (48000.0, 70, false));
        }
    }
};

/** Which MIDI ports a scan opens (lm::planMidiRescan). */
class MidiRescanPlanTest final : public juce::UnitTest
{
public:
    MidiRescanPlanTest() : juce::UnitTest ("MidiRescanPlan", "Audio") {}

    void runTest() override
    {
        using Seen = std::vector<lm::MidiDeviceSeen>;
        const Seen closed { { "Keys", "1", false } };
        const Seen withOther { { "Keys", "1", false }, { "Board", "2", false } };

        beginTest ("a port that failed to open is tried again when the device list changes, and only then");
        {
            expect (lm::planMidiRescan (closed, {}, false, { "Keys" }, false).enable.contains ("1"), "the first try");
            const auto idle = lm::planMidiRescan (closed, closed, true, { "Keys" }, false);
            expect (idle.enable.isEmpty() && idle.wanted.contains ("Keys"), "not at every scan");
            expect (lm::planMidiRescan (withOther, closed, true, { "Keys" }, false).enable == juce::StringArray ("1"), "another device came");
            expect (lm::planMidiRescan (closed, withOther, true, { "Keys" }, false).enable == juce::StringArray ("1"), "another device left");
            expect (lm::planMidiRescan (closed, closed, true, { "Keys" }, false, true).enable == juce::StringArray ("1"), "the system reported a change");
        }

        beginTest ("a port the user turned off stays closed when the list changes");
        {
            expect (lm::planMidiRescan (withOther, closed, true, {}, false, true).enable.isEmpty());
            const Seen twins { { "Keys", "1", true }, { "Keys", "3", false } };
            expect (lm::planMidiRescan (twins, twins, true, { "Keys" }, false, true).enable.isEmpty(), "one of two same-named ports");
            const Seen wasOpen { { "Keys", "1", true } };
            const auto off = lm::planMidiRescan (closed, wasOpen, true, { "Keys" }, false, true);
            expect (off.enable.isEmpty() && ! off.wanted.contains ("Keys"));
        }
    }
};

MidiRescanPlanTest midiRescanPlanTest;
ClipRateChangeTest clipRateChangeTest;

/** The status line of a device change (lm::audio::DeviceStatus). */
class DeviceStatusTest final : public juce::UnitTest
{
public:
    DeviceStatusTest() : juce::UnitTest ("DeviceStatus", "Audio") {}

    void runTest() override
    {
        beginTest ("the lost message keeps the missing input's note, and \"back\" carries none from before");
        {
            juce::String note, line;
            double now = 0.0;
            lm::audio::DeviceStatus status ({ [&] { return note; }, [&] (const juce::String& m) { line = m; }, [&] { return now; } });
            const juce::String missing ("The Input FX input (In 3) is not available on this device");

            note = missing;                 // the fallback has one input
            status.deviceChanged();
            expect (line == missing);
            now += 100.0;
            status.clipRate ("Sample rate changed");
            now += 500.0;
            status.reconnect ("Audio interface lost: X");
            expect (line.contains ("lost: X") && line.contains (missing) && line.contains ("Sample rate changed"), line);
            now += 100.0;
            status.deviceChanged();         // a late change message repeats the note
            expect (line.contains ("lost: X") && line.contains (missing), line);

            now += 60000.0;
            note = {};                      // the interface is back: its inputs are there
            status.reconnect ("Audio interface back: X");
            expect (line == "Audio interface back: X", line);
            line = {};
            status.deviceChanged();
            expect (line.isEmpty(), "nothing to say");
        }
    }
};

DeviceStatusTest deviceStatusTest;
} // namespace
