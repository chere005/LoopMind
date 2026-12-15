#include "AudioSetup.h"
#include "../engine/Types.h"

#include <array>
#include <cmath>

namespace lm::audio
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

juce::BigInteger activeOutputChannels (juce::BigInteger channels, int count, bool sameEndpoint)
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
        channels.setRange (0, std::min (count, 8), true);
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

bool hasInputs (juce::AudioIODevice* device, const juce::BigInteger& required)
{
    return usableDuplex (device) && (device->getActiveInputChannels() & required) == required;
}

bool improveDuplexLatency (juce::AudioDeviceManager& dm, const juce::Array<double>& supportedRates,
                           const juce::BigInteger& requiredInputs,
                           const std::function<bool()>& canApply)
{
    auto* device = dm.getCurrentAudioDevice();
    const auto initialLatency = driverRoundTripMs (*device);
    if (! initialLatency || *initialLatency < 5.0
         || device->getCurrentSampleRate() != 48000.0 || device->getCurrentBufferSizeSamples() > 32)
        return true;

    const auto initial = dm.getAudioDeviceSetup();
    auto best = initial;
    auto bestLatency = *initialLatency;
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
        if (hasInputs (tried, requiredInputs) && tried->getCurrentSampleRate() == rate)
        {
            const auto latency = driverRoundTripMs (*tried);
            if (latency && *latency < bestLatency)
            {
                best = dm.getAudioDeviceSetup();
                bestLatency = *latency;
            }
        }
    }

    // A rejected trial can close the device or lose channels at the higher rate.
    if (hasInputs (dm.getCurrentAudioDevice(), requiredInputs)
         && (dm.getAudioDeviceSetup() == best || (canApply && ! canApply())))
        return true;
    if (dm.setAudioDeviceSetup (best, true).isEmpty() && hasInputs (dm.getCurrentAudioDevice(), requiredInputs))
        return true;
    return best != initial && dm.setAudioDeviceSetup (initial, true).isEmpty()
           && hasInputs (dm.getCurrentAudioDevice(), requiredInputs);
}

juce::String firstErrorLine (const juce::String& error)
{
    return error.upToFirstOccurrenceOf ("\n", false, false);
}
} // namespace

juce::String recommendedDuplexDevice (juce::AudioDeviceManager& dm)
{
    if (auto* type = dm.getCurrentDeviceTypeObject())
    {
        auto setup = dm.getAudioDeviceSetup();
        const auto route = chooseRoute (setup, *type, false);
        setup.inputDeviceName = route.input;
        setup.outputDeviceName = route.output;
        if (route.input.isNotEmpty() && ! splitDevices (setup, type->getTypeName()))
            return route.output;
    }
    return {};
}

bool usesSplitDevices (juce::AudioDeviceManager& dm)
{
    return splitDevices (dm.getAudioDeviceSetup(), dm.getCurrentAudioDeviceType());
}

std::optional<double> driverRoundTripMs (juce::AudioIODevice& device)
{
    const auto rate = device.getCurrentSampleRate();
    const auto input = device.getInputLatencyInSamples();
    const auto output = device.getOutputLatencyInSamples();
    if (rate > 0.0 && input >= 0 && output >= 0 && input + output > 0)
        return (input + output) * 1000.0 / rate;
    return {};
}

juce::String configureLowLatency (juce::AudioDeviceManager& dm, double requiredSampleRate,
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
    std::unique_ptr<juce::AudioIODevice> probe;
    auto* device = dm.getCurrentAudioDevice();
    if (device == nullptr || ! (sameInput && sameOutput))
    {
        probe.reset (type->createDevice (route.output, route.input));
        device = probe.get();
    }
    if (device == nullptr)
        return "The selected interface is unavailable.";

    const auto inputs = std::min (device->getInputChannelNames().size(), kMaxDeviceChannels);
    const auto outputs = std::min (device->getOutputChannelNames().size(), kMaxDeviceChannels);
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
        // Keep an already fast duplex clock when the user expands its input mask.
        if (evaluateRates && sameInput && sameOutput && hadOpenDevice && ! usesSplitDevices (dm)
             && supportedRates.contains (previous.sampleRate))
            if (const auto currentLatency = driverRoundTripMs (*existing); currentLatency && *currentLatency < 5.0)
                rates.add (previous.sampleRate);
        if (supportedRates.contains (48000.0))
            rates.addIfNotAlreadyThere (48000.0);
        if (supportedRates.contains (previous.sampleRate))
            rates.addIfNotAlreadyThere (previous.sampleRate);
        if (rates.isEmpty())
            rates.add (supportedRates.isEmpty() ? 0.0 : supportedRates[0]);
    }

    juce::Array<int> buffers;
    const auto preferredBuffers = tryHigherRates ? std::array { 16, 32, 64 } : std::array { 32, 64, 16 };
    for (const auto low : preferredBuffers)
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
    candidate.inputChannels.clear();
    candidate.inputChannels.setRange (0, inputs, true);
    candidate.useDefaultInputChannels = false;
    candidate.outputChannels = activeOutputChannels (candidate.outputChannels, outputs, sameOutput);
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
            if (canApply && ! canApply())
                return restorePrevious ("Stop the transport to change the audio setup.");
            candidate.bufferSize = buffer;
            failure = dm.setAudioDeviceSetup (candidate, true);
            auto* opened = dm.getCurrentAudioDevice();
            if (failure.isNotEmpty())
                continue;
            if (hasInputs (opened, candidate.inputChannels)
                 && (requiredSampleRate <= 0.0 || std::abs (opened->getCurrentSampleRate() - requiredSampleRate) < 0.5))
            {
                if (! evaluateRates || splitDevices (dm.getAudioDeviceSetup(), type->getTypeName())
                     || improveDuplexLatency (dm, supportedRates, candidate.inputChannels, canApply))
                    return {};
                return restorePrevious ("The interface could not reopen its successful low-latency setup.");
            }
            failure = "The interface could not open all its inputs at the requested settings.";
        }
    }

    return restorePrevious (failure);
}

std::unique_ptr<juce::XmlElement> deviceStateToSave (juce::AudioDeviceManager& dm)
{
    auto state = dm.createStateXml();
    auto* device = dm.getCurrentAudioDevice();
    if (device == nullptr || ! device->isOpen())
        return state;   // nothing running: keep the last explicit choice

    const auto setup = dm.getAudioDeviceSetup();
    if (state != nullptr)
    {
        const auto single = state->getStringAttribute ("audioDeviceName");
        const auto chosenIn = single.isNotEmpty() ? single : state->getStringAttribute ("audioInputDeviceName");
        const auto chosenOut = single.isNotEmpty() ? single : state->getStringAttribute ("audioOutputDeviceName");
        if (state->getStringAttribute ("deviceType") != dm.getCurrentAudioDeviceType()
             || chosenIn != setup.inputDeviceName || chosenOut != setup.outputDeviceName)
            return state;   // a fallback device: the saved choice stays for the next start
    }
    else
    {
        state = std::make_unique<juce::XmlElement> ("DEVICESETUP");
        state->setAttribute ("deviceType", dm.getCurrentAudioDeviceType());
        state->setAttribute ("audioOutputDeviceName", setup.outputDeviceName);
        state->setAttribute ("audioInputDeviceName", setup.inputDeviceName);
    }

    state->setAttribute ("audioDeviceRate", device->getCurrentSampleRate());
    state->setAttribute ("audioDeviceBufferSize", device->getCurrentBufferSizeSamples());
    // explicit masks, so the next start opens exactly these channels (not the device default)
    const auto ins = device->getActiveInputChannels();
    const auto outs = device->getActiveOutputChannels();
    if (setup.inputDeviceName.isNotEmpty())
        state->setAttribute ("audioDeviceInChans", ins.isZero() ? juce::String ("0") : ins.toString (2));
    if (setup.outputDeviceName.isNotEmpty() && ! outs.isZero())
        state->setAttribute ("audioDeviceOutChans", outs.toString (2));
    return state;
}

DeviceStateSaver::DeviceStateSaver (juce::AudioDeviceManager& dm, std::function<void()> onSave, int settle)
    : manager (dm), save (std::move (onSave)), settleMs (settle)
{
    manager.addChangeListener (this);
    // the device was opened before anything listened (AudioDeviceManager drops change messages
    // that have no listener yet): save what actually opened, which can differ from the saved
    // state (a driver that refused the saved rate), once it settles
    pending = true;
    startTimer (settleMs);
}

DeviceStateSaver::~DeviceStateSaver()
{
    manager.removeChangeListener (this);
    stopTimer();
}

void DeviceStateSaver::flush()
{
    stopTimer();
    if (! pending)
        return;
    pending = false;
    // a change that leaves the state to save as it was (a reconnect attempt that failed again,
    // every few seconds while an interface is away) writes nothing
    const auto state = deviceStateToSave (manager);
    const auto text = state != nullptr ? state->toString() : juce::String();
    if (savedOnce && text == lastSaved)
        return;
    savedOnce = true;
    lastSaved = text;
    if (save)
        save();
}

void DeviceStateSaver::changeListenerCallback (juce::ChangeBroadcaster*)
{
    pending = true;
    startTimer (settleMs);   // restarts while changes keep arriving
}

void DeviceStateSaver::timerCallback()
{
    flush();
}
} // namespace lm::audio
