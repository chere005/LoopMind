#include "PedalboardFbvPort.h"

#include <algorithm>

namespace lm
{
PedalboardFbvPort& PedalboardFbvPort::shared()
{
    static PedalboardFbvPort* port = new PedalboardFbvPort();   // lives to the end of the process (MIDI threads may still call)
    return *port;
}

PedalboardFbvPort::~PedalboardFbvPort()
{
    stopTimer();
    closeAll();
}

void PedalboardFbvPort::listen (int listener, bool on)
{
    const auto it = std::find (listeners.begin(), listeners.end(), listener);
    if (on && it == listeners.end())
        listeners.push_back (listener);
    else if (! on && it != listeners.end())
        listeners.erase (it);

    if (listeners.empty())
    {
        stopTimer();
        closeAll();
    }
    else
    {
        rescan();
        startTimer (2000);   // a board plugged in later is picked up
    }
}

juce::StringArray PedalboardFbvPort::openPortNames() const
{
    return names;
}

void PedalboardFbvPort::closeAll()
{
    inputs.clear();
    names.clear();
    lastWanted.clear();
    open.store (0);
    found.store (0);
    failed.store (0);
}

void PedalboardFbvPort::timerCallback()
{
    rescan();
}

void PedalboardFbvPort::rescan()
{
    juce::StringArray wanted;
    std::vector<juce::MidiDeviceInfo> wantedDevices;
    for (const auto& device : juce::MidiInput::getAvailableDevices())
        if (isFbvDeviceName (device.name))
        {
            wanted.add (device.name);
            wantedDevices.push_back (device);
        }
    if (wanted == lastWanted)
        return;
    closeAll();
    lastWanted = wanted;
    for (const auto& device : wantedDevices)
        if (auto input = MidiInputPort::open (device, [this] (const auto& p, const auto& m) { receive (p, m); }))
        {
            names.add (device.name);
            inputs.push_back (std::move (input));
        }
    open.store ((int) inputs.size());
    found.store (wanted.size());
    failed.store (wanted.size() - (int) inputs.size());
}

void PedalboardFbvPort::receive (const MidiInputPort& source, const juce::MidiMessage& message)
{
    {
        const std::scoped_lock lock (duplicateLock);
        if (! duplicates.accept (source.identifier, source.name, message.getRawData(), message.getRawDataSize(),
                                 juce::Time::getMillisecondCounterHiRes()))
            return;
    }
    PedalboardLive::shared().deliverDirect (message.getRawData(), message.getRawDataSize());
}
} // namespace lm
