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
    inputs.clear();   // stops each input before it is destroyed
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
    juce::StringArray wanted, wantedIds;
    for (const auto& device : juce::MidiInput::getAvailableDevices())
        if (isFbvDeviceName (device.name))
        {
            wanted.add (device.name);
            wantedIds.add (device.identifier);
        }
    if (wanted == lastWanted)
        return;
    closeAll();
    lastWanted = wanted;
    for (int i = 0; i < wanted.size(); ++i)
        if (auto input = juce::MidiInput::openDevice (wantedIds[i], this))
        {
            input->start();
            names.add (wanted[i]);
            inputs.push_back (std::move (input));
        }
    open.store ((int) inputs.size());
    found.store (wanted.size());
    failed.store (wanted.size() - (int) inputs.size());
}

void PedalboardFbvPort::handleIncomingMidiMessage (juce::MidiInput* source, const juce::MidiMessage& message)
{
    if (source != nullptr)
    {
        const std::scoped_lock lock (duplicateLock);
        if (! duplicates.accept (source->getIdentifier(), source->getName(), message.getRawData(), message.getRawDataSize(),
                                 juce::Time::getMillisecondCounterHiRes()))
            return;
    }
    PedalboardLive::shared().deliverDirect (message.getRawData(), message.getRawDataSize());
}
} // namespace lm
