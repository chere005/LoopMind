#include "audio/AudioReconnect.h"
#include "audio/AudioSetup.h"
#include "engine/Types.h"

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

    // reconnect: the Scarlett on USB
    bool scarlettPresent = true;
    bool listsAbsent = true;          // ASIO: the driver stays listed (registry) while unplugged
    bool companionEndpoints = false;  // a second type ("Windows Audio") lists its endpoints
    int failOpens = 0;                // the next opens fail although the unit is there
    int scarlettOpens = 0;
    uint64_t callbacks = 0;           // audio callbacks delivered (the engine's block counter)
    double absentOpenMs = 0.0;        // how long an open of the absent unit holds the thread
    double clockMs = 0.0;             // the reconnect's clock: a slow open advances it
    bool failOthers = false;          // opening the built-in microphone / speakers fails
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
        if (! (inputOnScarlett || outputOnScarlett) && fake.failOthers)
            return "The fixture refused this device";
        if (inputOnScarlett || outputOnScarlett)
        {
            ++fake.scarlettOpens;
            if (! fake.scarlettPresent)
            {
                fake.clockMs += fake.absentOpenMs;
                return "No such device";
            }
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
};

class FakeDeviceType final : public juce::AudioIODeviceType
{
public:
    explicit FakeDeviceType (FakeDriver& f) : juce::AudioIODeviceType (kDeviceType), fake (f) {}

    void scanForDevices() override {}
    juce::StringArray getDeviceNames (bool input) const override
    {
        if (! fake.scarlettPresent && ! fake.listsAbsent)
            return { input ? kMicrophone : kSpeakers };
        return { input ? kMicrophone : kSpeakers, kScarlett };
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
            rig.run (1500.0);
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

        beginTest ("clips wait while a fallback runs at another rate, and are not converted when the interface returns at theirs");
        {
            using lm::audio::ClipRateStep;
            using lm::audio::clipRateStep;
            expect (clipRateStep (44100.0, 48000.0, true, 1000.0) == ClipRateStep::wait);       // the Scarlett just dropped
            expect (clipRateStep (44100.0, 44100.0, false, 0.0) == ClipRateStep::nothing);      // back at 44.1: no conversion at all
            expect (clipRateStep (44100.0, 48000.0, true, lm::audio::kClipRateGraceMs) == ClipRateStep::convert);   // a long absence
            expect (clipRateStep (44100.0, 48000.0, false, 0.0) == ClipRateStep::convert);      // the player's own choice
            expect (clipRateStep (0.0, 48000.0, false, 0.0) == ClipRateStep::nothing);

            // the reconnect says how long the chosen interface has been away
            FakeDriver fake;
            fake.listsAbsent = false;   // Windows Audio: JUCE opens the default device meanwhile
            Rig rig (fake);
            expect (rig.manager.openChosen (44100.0, 32).isEmpty());
            rig.keep();
            rig.run (2000.0);
            fake.scarlettPresent = false;
            rig.manager.fakeType().announce();
            rig.run (5000.0);
            expect (rig.keeper->status() == Status::lost);
            const auto away = rig.keeper->lostForMs (rig.now);
            expect (away > 4000.0 && away < 6000.0, juce::String (away));
            expect (clipRateStep (44100.0, rig.manager.getCurrentAudioDevice()->getCurrentSampleRate(), true, away)
                    != ClipRateStep::convert);
            fake.scarlettPresent = true;
            rig.manager.fakeType().announce();
            rig.run (500.0);
            expectEquals (rig.manager.getCurrentAudioDevice()->getCurrentSampleRate(), 44100.0);
            expectEquals (rig.keeper->lostForMs (rig.now), 0.0);
        }
    }
};

AudioReconnectTest audioReconnectTest;
} // namespace
