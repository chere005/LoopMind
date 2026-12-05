#include "SettingsPanel.h"
#include "LoopMindLookAndFeel.h"

#include <cmath>
#include <optional>

namespace lm
{
namespace
{
struct AudioRoute
{
    juce::String input, output;
};

juce::String endpointIdentity (const juce::String& name)
{
    if (name.endsWithChar (')'))
        return name.fromLastOccurrenceOf (" (", false, false).dropLastCharacters (1).trim();
    return {};
}

std::optional<AudioRoute> pairedRoute (const juce::String& selected, bool outputSelected,
                                       const juce::StringArray& inputs, const juce::StringArray& outputs,
                                       bool allowEndpointNames)
{
    if (selected.isEmpty())
        return {};

    const auto& from = outputSelected ? outputs : inputs;
    const auto& opposite = outputSelected ? inputs : outputs;
    const auto selectedIndex = from.indexOf (selected, true);
    if (selectedIndex < 0)
        return {};

    auto oppositeIndex = opposite.indexOf (selected, true);
    if (oppositeIndex < 0 && allowEndpointNames)
    {
        const auto identity = endpointIdentity (selected);
        if (identity.isNotEmpty())
        {
            for (int i = 0; i < opposite.size(); ++i)
            {
                if (! identity.equalsIgnoreCase (endpointIdentity (opposite[i])))
                    continue;

                // Friendly names may collide when two identical interfaces are attached.
                if (oppositeIndex >= 0)
                    return {};
                oppositeIndex = i;
            }
        }
    }

    if (oppositeIndex < 0)
        return {};

    return outputSelected ? AudioRoute { opposite[oppositeIndex], from[selectedIndex] }
                          : AudioRoute { from[selectedIndex], opposite[oppositeIndex] };
}

bool isExternalInterface (const juce::String& name)
{
    for (const auto* excluded : { "Bluetooth", "AirPods", "BlackHole", "Loopback", "Aggregate", "Multi-Output" })
        if (name.containsIgnoreCase (excluded))
            return false;

    for (const auto* interfaceName : { "USB", "Thunderbolt", "Scarlett", "Focusrite", "MOTU", "RME", "Audient",
                                       "PreSonus", "Steinberg", "Behringer", "Apollo", "Universal Audio" })
        if (name.containsIgnoreCase (interfaceName))
            return true;

    return false;
}

AudioRoute chooseRoute (const juce::AudioDeviceManager::AudioDeviceSetup& setup,
                        juce::AudioIODeviceType& type, bool preferExternal)
{
    const auto inputs = type.getDeviceNames (true);
    const auto outputs = type.getDeviceNames (false);
    const bool separateEndpointNames = type.getTypeName().startsWithIgnoreCase ("Windows Audio");
    const auto byOutput = pairedRoute (setup.outputDeviceName, true, inputs, outputs, separateEndpointNames);
    const auto byInput = pairedRoute (setup.inputDeviceName, false, inputs, outputs, separateEndpointNames);

    if (byOutput && (! preferExternal || isExternalInterface (byOutput->output)))
        return *byOutput;
    if (byInput && (! preferExternal || isExternalInterface (byInput->input)))
        return *byInput;

    for (const auto& output : outputs)
        if (isExternalInterface (output))
            if (const auto pair = pairedRoute (output, true, inputs, outputs, separateEndpointNames))
                return *pair;

    if (byOutput) return *byOutput;
    if (byInput) return *byInput;
    return { setup.inputDeviceName, setup.outputDeviceName };
}

juce::BigInteger activeChannels (juce::BigInteger channels, int count, bool sameEndpoint, int defaultCount)
{
    if (sameEndpoint)
    {
        const auto extras = channels.getHighestBit() + 1 - count;
        if (extras > 0)
            channels.setRange (count, extras, false);
    }
    else
    {
        channels.clear();
    }

    if (channels.isZero())
        channels.setRange (0, std::min (count, defaultCount), true);
    return channels;
}

bool splitDevices (const juce::AudioDeviceManager::AudioDeviceSetup& setup, const juce::String& type)
{
    if (setup.inputDeviceName.isEmpty() || setup.outputDeviceName.isEmpty()
         || setup.inputDeviceName.equalsIgnoreCase (setup.outputDeviceName))
        return false;
    if (type.startsWithIgnoreCase ("Windows Audio"))
    {
        const auto input = endpointIdentity (setup.inputDeviceName);
        if (input.isNotEmpty() && input.equalsIgnoreCase (endpointIdentity (setup.outputDeviceName)))
            return false;
    }
    return true;
}

bool usableDuplex (juce::AudioIODevice* device)
{
    return device != nullptr && device->isOpen() && ! device->getActiveInputChannels().isZero()
           && ! device->getActiveOutputChannels().isZero();
}

std::optional<double> driverTripMs (juce::AudioIODevice& device)
{
    const auto rate = device.getCurrentSampleRate();
    const auto input = device.getInputLatencyInSamples();
    const auto output = device.getOutputLatencyInSamples();
    if (rate > 0.0 && input >= 0 && output >= 0 && input + output > 0)
        return (input + output) * 1000.0 / rate;
    return {};
}

bool improveDuplexLatency (juce::AudioDeviceManager& dm, const juce::Array<double>& supportedRates,
                           const std::function<bool()>& canApply)
{
    auto* device = dm.getCurrentAudioDevice();
    const auto initialLatency = driverTripMs (*device);
    if (! initialLatency || *initialLatency < 5.0
         || device->getCurrentSampleRate() != 48000.0 || device->getCurrentBufferSizeSamples() != 32)
        return true;

    const auto initial = dm.getAudioDeviceSetup();
    auto best = initial;
    auto bestLatency = *initialLatency;
    // Trying the lower high rate first saves a restart on devices that are fastest at 96 kHz.
    for (const auto rate : { 88200.0, 96000.0 })
    {
        if (! supportedRates.contains (rate))
            continue;
        if (canApply && ! canApply())
            break;

        auto trial = initial;
        trial.sampleRate = rate;
        if (dm.setAudioDeviceSetup (trial, true).isNotEmpty())
            continue;

        auto* tried = dm.getCurrentAudioDevice();
        if (usableDuplex (tried) && tried->getCurrentSampleRate() == rate)
        {
            const auto latency = driverTripMs (*tried);
            if (latency && *latency < bestLatency)
            {
                best = dm.getAudioDeviceSetup();
                bestLatency = *latency;
            }
        }
    }

    // A rejected trial can close the device. Try the best setup, then the initial 48 kHz pair.
    if (usableDuplex (dm.getCurrentAudioDevice())
         && (dm.getAudioDeviceSetup() == best || (canApply && ! canApply())))
        return true;
    if (dm.setAudioDeviceSetup (best, true).isEmpty() && usableDuplex (dm.getCurrentAudioDevice()))
        return true;
    return best != initial && dm.setAudioDeviceSetup (initial, true).isEmpty()
           && usableDuplex (dm.getCurrentAudioDevice());
}

juce::String firstErrorLine (const juce::String& error)
{
    return error.upToFirstOccurrenceOf ("\n", false, false);
}
} // namespace

SettingsPanel::SettingsPanel (juce::AudioDeviceManager& dm, Engine& e, MidiInputRouter& router)
    : deviceManager (dm), engine (e), midiRouter (router),
      selector (dm, 0, 32, 0, 32, true, false, false, false)
{
    addAndMakeVisible (selector);

    latencyLabel.setFont (juce::Font (juce::FontOptions (17.0f, juce::Font::bold)));
    latencyLabel.setColour (juce::Label::textColourId, Palette::selected);
    latencyLabel.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (latencyLabel);

    routeLabel.setFont (uiFont (14.0f));
    routeLabel.setColour (juce::Label::textColourId, Palette::textDim);
    routeLabel.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (routeLabel);

    profileStatus.setFont (uiFont (14.0f));
    profileStatus.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (profileStatus);
    lowLatency.setTooltip ("Use one interface for both directions and select a lower-latency buffer");
    lowLatency.onClick = [this] { applyLowLatency(); };
    addAndMakeVisible (lowLatency);

    midiStatus.setFont (juce::Font (juce::FontOptions (15.0f)));
    midiStatus.setJustificationType (juce::Justification::topLeft);
    addAndMakeVisible (midiStatus);

    hint.setFont (juce::Font (juce::FontOptions (14.0f)));
    hint.setColour (juce::Label::textColourId, Palette::textDim);
    hint.setJustificationType (juce::Justification::topLeft);
    hint.setText ("For software monitoring through the track FX, turn off hardware Direct Monitor on the interface. "
                  "A positive calibration offset moves recordings earlier. Enabled MIDI inputs reopen automatically "
                  "after sleep or replug.",
                  juce::dontSendNotification);
    addAndMakeVisible (hint);

    calibration.setRange (-50.0, 50.0, 0.1);
    calibration.setValue (engine.transport().calibrationMs.load(), juce::dontSendNotification);
    calibration.onValueChange = [this] { if (onCalibrationChanged) onCalibrationChanged (calibration.getValue()); };

    feedback.setRange (0.0, 1.0, 0.01);
    feedback.setValue (engine.transport().feedback.load(), juce::dontSendNotification);
    feedback.onValueChange = [this] { if (onFeedbackChanged) onFeedbackChanged (feedback.getValue()); };

    maxClip.setRange (10.0, 600.0, 1.0);
    maxClip.setValue (engine.getMaxClipSeconds(), juce::dontSendNotification);
    maxClip.setTooltip ("Memory preallocated per recording slot (applies to the next recordings)");
    // apply once the drag ends: each change reallocates the record pool
    maxClip.onValueChange = [this] { if (! maxClip.isMouseButtonDown() && onMaxClipSecondsChanged) onMaxClipSecondsChanged (maxClip.getValue()); };
    maxClip.onDragEnd = [this] { if (onMaxClipSecondsChanged) onMaxClipSecondsChanged (maxClip.getValue()); };

    for (juce::Component* c : std::initializer_list<juce::Component*> { &calibrationLabel, &calibration, &feedbackLabel, &feedback,
                                                                       &maxClipLabel, &maxClip })
        addAndMakeVisible (c);

    timerCallback();
    startTimerHz (4);
}

SettingsPanel::~SettingsPanel()
{
    stopTimer();
}

juce::String SettingsPanel::latencySummary (juce::AudioDeviceManager& dm, const Engine& e)
{
    auto* d = dm.getCurrentAudioDevice();
    if (d == nullptr)
        return "No audio device";

    const auto sr = d->getCurrentSampleRate();
    if (sr <= 0)
        return "No audio device";

    const auto in = d->getInputLatencyInSamples();
    const auto out = d->getOutputLatencyInSamples();
    const auto buf = d->getCurrentBufferSizeSamples();
    auto ms = [sr] (double samples) { return juce::String (samples * 1000.0 / sr, 1) + " ms"; };
    return dm.getCurrentAudioDeviceType() + "  " + juce::String (sr / 1000.0, 1) + " kHz  buffer " + juce::String (buf)
           + "  |  driver round trip " + ms (in + out) + " (in " + ms (in) + ", out " + ms (out) + ")"
           + "  |  record shift " + ms ((double) e.transport().latencySamples.load());
}

juce::String SettingsPanel::configureLowLatency (juce::AudioDeviceManager& dm, double requiredSampleRate,
                                                   bool preferExternal, const std::function<bool()>& canApply,
                                                   bool tryHigherRates)
{
    auto* type = dm.getCurrentDeviceTypeObject();
    if (type == nullptr)
        return "No audio device type is available.";

    const auto previous = dm.getAudioDeviceSetup();
    auto* existing = dm.getCurrentAudioDevice();
    const bool hadOpenDevice = existing != nullptr && existing->isOpen();
    type->scanForDevices();
    const auto route = chooseRoute (previous, *type, preferExternal);
    if (route.input.isEmpty() || route.output.isEmpty())
        return "Choose an interface with both input and output channels.";

    const bool sameInput = route.input == previous.inputDeviceName;
    const bool sameOutput = route.output == previous.outputDeviceName;
    const bool evaluateRates = tryHigherRates && requiredSampleRate <= 0.0;
    if (evaluateRates && sameInput && sameOutput && usableDuplex (existing)
         && ! splitDevices (previous, type->getTypeName()) && existing->getCurrentBufferSizeSamples() == 32)
    {
        const auto rate = existing->getCurrentSampleRate();
        const auto latency = driverTripMs (*existing);
        if (latency && *latency < 5.0 && (rate == 48000.0 || rate == 88200.0 || rate == 96000.0))
            return {};
    }
    std::unique_ptr<juce::AudioIODevice> probe;
    auto* device = dm.getCurrentAudioDevice();
    if (device == nullptr || ! (sameInput && sameOutput))
    {
        probe.reset (type->createDevice (route.output, route.input));
        device = probe.get();
    }
    if (device == nullptr)
        return "The selected interface is unavailable.";

    const auto inputs = device->getInputChannelNames().size();
    const auto outputs = device->getOutputChannelNames().size();
    const auto supportedRates = device->getAvailableSampleRates();
    auto supportedBuffers = device->getAvailableBufferSizes();
    probe.reset();
    if (inputs == 0 || outputs == 0)
        return "The selected interface needs input and output channels.";

    juce::Array<double> rates;
    if (requiredSampleRate > 0.0)
    {
        for (const auto rate : supportedRates)
            if (std::abs (requiredSampleRate - rate) < 0.5)
                rates.addIfNotAlreadyThere (rate);
        if (rates.isEmpty())
            return "Choose an interface that supports this project's " + juce::String (requiredSampleRate / 1000.0, 1)
                   + " kHz sample rate.";
    }
    else
    {
        if (supportedRates.contains (48000.0))
            rates.add (48000.0);
        if (supportedRates.contains (previous.sampleRate))
            rates.addIfNotAlreadyThere (previous.sampleRate);
        if (rates.isEmpty())
            rates.add (supportedRates.isEmpty() ? 0.0 : supportedRates[0]);
    }

    juce::Array<int> buffers;
    for (const auto low : { 32, 64 })
        if (supportedBuffers.contains (low))
            buffers.add (low);

    if (buffers.isEmpty())
    {
        supportedBuffers.sort();
        for (auto size : supportedBuffers)
            if (size >= 32)
            {
                buffers.add (size);
                break;
            }
        if (buffers.isEmpty())
            buffers.add (supportedBuffers.isEmpty() ? 0 : supportedBuffers.getLast());
    }

    auto candidate = previous;
    candidate.inputDeviceName = route.input;
    candidate.outputDeviceName = route.output;
    candidate.inputChannels = activeChannels (candidate.inputChannels, inputs, sameInput, 2);
    candidate.outputChannels = activeChannels (candidate.outputChannels, outputs, sameOutput, 8);
    candidate.useDefaultInputChannels = sameInput && previous.useDefaultInputChannels
                                     && candidate.inputChannels == previous.inputChannels;
    candidate.useDefaultOutputChannels = sameOutput && previous.useDefaultOutputChannels
                                      && candidate.outputChannels == previous.outputChannels;

    if (canApply && ! canApply())
        return "Stop the transport to change the audio setup.";

    const auto restorePrevious = [&] (const juce::String& failure)
    {
        const auto restore = dm.setAudioDeviceSetup (previous, true);
        auto* restored = dm.getCurrentAudioDevice();
        if (restore.isNotEmpty() || (hadOpenDevice && (restored == nullptr || ! restored->isOpen())))
            return "Could not reopen the previous audio setup. " + firstErrorLine (restore);
        return "Restored the previous audio setup. " + firstErrorLine (failure);
    };

    juce::String failure;
    for (const auto rate : rates)
    {
        candidate.sampleRate = rate;
        for (const auto buffer : buffers)
        {
            candidate.bufferSize = buffer;
            failure = dm.setAudioDeviceSetup (candidate, true);
            auto* opened = dm.getCurrentAudioDevice();
            if (failure.isNotEmpty())
                continue;
            if (usableDuplex (opened)
                 && (requiredSampleRate <= 0.0 || std::abs (opened->getCurrentSampleRate() - requiredSampleRate) < 0.5))
            {
                if (! evaluateRates || splitDevices (dm.getAudioDeviceSetup(), type->getTypeName())
                     || improveDuplexLatency (dm, supportedRates, canApply))
                    return {};
                return restorePrevious ("The interface could not reopen its successful low-latency setup.");
            }
            failure = "The interface rejected the requested input, output or sample rate.";
        }
    }

    return restorePrevious (failure);
}

bool SettingsPanel::transportInUse() const noexcept
{
    const auto& transport = engine.transport();
    if (transport.running.load() || transport.stopping.load())
        return true;
    const int tracks = transport.numTracks.load();
    const int scenes = transport.numScenes.load();
    for (int track = 0; track < tracks; ++track)
        for (int scene = 0; scene < scenes; ++scene)
        {
            const auto& slot = engine.slotStatus (track, scene);
            const auto state = slot.getState();
            if (state == ClipState::Recording || state == ClipState::ArmedRecord || state == ClipState::Overdubbing
                 || slot.capturing.load())
                return true;
        }
    return false;
}

void SettingsPanel::applyLowLatency()
{
    if (transportInUse())
        return;

    bool hasClips = false;
    for (int t = 0; t < kMaxTracks; ++t)
        for (int scene = 0; scene < kMaxScenes; ++scene)
            hasClips = hasClips || engine.slotStatus (t, scene).length.load() > 0;

    lastProfileMessage = configureLowLatency (deviceManager, hasClips ? engine.getSampleRate() : 0.0, false,
                                              [this] { return ! transportInUse(); }, true);
    lastProfileSetup = deviceManager.getAudioDeviceSetup();
    lastProfileFailed = lastProfileMessage.isNotEmpty();
    if (! lastProfileFailed)
    {
        auto* current = deviceManager.getCurrentAudioDevice();
        if (splitDevices (deviceManager.getAudioDeviceSetup(), deviceManager.getCurrentAudioDeviceType()))
            lastProfileMessage = "Buffer set. Choose one interface for both directions to remove split-device latency.";
        else if (current != nullptr && current->getCurrentBufferSizeSamples() > 64)
            lastProfileMessage = "Paired input and output set. This interface requires a larger buffer.";
        else
            lastProfileMessage = "Low-latency audio set.";
    }
    timerCallback();
}

void SettingsPanel::timerCallback()
{
    latencyLabel.setText (latencySummary (deviceManager, engine), juce::dontSendNotification);
    const auto setup = deviceManager.getAudioDeviceSetup();
    if (lastProfileSetup && *lastProfileSetup != setup)
    {
        lastProfileMessage.clear();
        lastProfileFailed = false;
        lastProfileSetup.reset();
    }
    const auto input = setup.inputDeviceName.isNotEmpty() ? setup.inputDeviceName : juce::String ("None");
    const auto output = setup.outputDeviceName.isNotEmpty() ? setup.outputDeviceName : juce::String ("None");
    routeLabel.setText ("Input: " + input + "    |    Output: " + output, juce::dontSendNotification);

    const auto busy = transportInUse();
    lowLatency.setEnabled (! busy);
    profileStatus.setText (busy ? "Stop the transport to change the audio setup."
                                : (lastProfileMessage.isEmpty() && splitDevices (setup, deviceManager.getCurrentAudioDeviceType())
                                      ? juce::String ("Separate devices can add monitoring latency.")
                                      : lastProfileMessage),
                           juce::dontSendNotification);
    profileStatus.setColour (juce::Label::textColourId, lastProfileFailed && ! busy ? Palette::overdubbing
                                                                                  : Palette::textDim);

    juce::String s = "MIDI inputs: ";
    const auto status = midiRouter.getStatus();
    if (status.empty())
        s << "none enabled";
    for (const auto& d : status)
        s << "\n  " << d.name << ": " << (d.present ? (d.enabled ? "connected" : "reopening...") : "disconnected (waiting for it to return)");
    midiStatus.setText (s, juce::dontSendNotification);
}

void SettingsPanel::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
}

void SettingsPanel::resized()
{
    auto r = getLocalBounds().reduced (12);
    auto header = r.removeFromTop (81);
    latencyLabel.setBounds (header.removeFromTop (26));
    routeLabel.setBounds (header.removeFromTop (22));
    auto actionRow = header.removeFromTop (32);
    lowLatency.setBounds (actionRow.removeFromLeft (180));
    actionRow.removeFromLeft (10);
    profileStatus.setBounds (actionRow);
    r.removeFromTop (6);

    auto bottom = r.removeFromBottom (222);
    selector.setBounds (r);
    auto row = [&bottom] (juce::Label& l, juce::Component& c)
    {
        auto line = bottom.removeFromTop (30);
        l.setBounds (line.removeFromLeft (190));
        c.setBounds (line.removeFromLeft (juce::jmin (420, line.getWidth())).reduced (0, 2));
    };
    row (calibrationLabel, calibration);
    row (feedbackLabel, feedback);
    row (maxClipLabel, maxClip);
    auto rest = bottom.reduced (0, 4);
    midiStatus.setBounds (rest.removeFromLeft (rest.getWidth() / 2));
    hint.setBounds (rest);
}
} // namespace lm
