#include "MidiInputRouter.h"

namespace lm
{
MidiInputRouter::MidiInputRouter (juce::AudioDeviceManager& dm, Engine& e)
    : deviceManager (dm), engine (e)
{
}

MidiInputRouter::~MidiInputRouter()
{
    stopTimer();
    listConnection = {};
    deviceManager.removeMidiInputDeviceCallback ({}, this);
}

void MidiInputRouter::start (const juce::StringArray& wantedNames, bool enableAllIfEmpty)
{
    wanted = wantedNames;

    if (wanted.isEmpty() && enableAllIfEmpty)
        for (const auto& d : juce::MidiInput::getAvailableDevices())
            wanted.addIfNotAlreadyThere (d.name);

    // an empty identifier = receive from every enabled device
    deviceManager.addMidiInputDeviceCallback ({}, this);

    // the OS reports removals and arrivals: a quick replug between two polls is still seen
    // as "gone, then back", so the dead handle gets reopened
    listConnection = juce::MidiDeviceListConnection::make ([this] { rescan(); });

    rescan();
    lastTick = juce::Time::getMillisecondCounter();
    startTimer (2000);
}

void MidiInputRouter::handleIncomingMidiMessage (juce::MidiInput*, const juce::MidiMessage& m)
{
    // MIDI device thread -> lock-free queue; applied at the start of the next audio block
    engine.pushMidi (m.getRawData(), m.getRawDataSize());
}

void MidiInputRouter::timerCallback()
{
    // timers do not run while the PC sleeps: a long gap means we just resumed, and
    // handles that still look open may be dead
    const auto nowMs = juce::Time::getMillisecondCounter();
    if (lastTick != 0 && nowMs - lastTick > 6000)
        forceReopen = true;
    lastTick = nowMs;
    rescan();
}

void MidiInputRouter::rescan()
{
    const auto devices = juce::MidiInput::getAvailableDevices();
    std::vector<MidiDeviceSeen> now;
    for (const auto& d : devices)
        now.push_back ({ d.name, d.identifier, deviceManager.isMidiInputDeviceEnabled (d.identifier) });

    const auto plan = planMidiRescan (now, lastScan, hadScan, wanted, forceReopen);
    forceReopen = false;

    bool statusChanged = false;
    for (const auto& id : plan.disable)
        if (deviceManager.isMidiInputDeviceEnabled (id))
        {
            deviceManager.setMidiInputDeviceEnabled (id, false);
            statusChanged = true;
        }
    for (const auto& id : plan.reopen)
    {
        deviceManager.setMidiInputDeviceEnabled (id, false);
        deviceManager.setMidiInputDeviceEnabled (id, true);
        statusChanged = true;
    }
    for (const auto& id : plan.enable)
    {
        deviceManager.setMidiInputDeviceEnabled (id, true);
        statusChanged = true;
    }

    // remember the state after our own changes, so they are not mistaken for the user's
    for (auto& d : now)
        d.enabled = deviceManager.isMidiInputDeviceEnabled (d.identifier);

    if (now.size() != lastScan.size())
        statusChanged = true;
    else
        for (size_t i = 0; i < now.size(); ++i)
            if (now[i].identifier != lastScan[i].identifier || now[i].enabled != lastScan[i].enabled)
                statusChanged = true;

    lastScan = std::move (now);
    hadScan = true;
    wanted = plan.wanted;
    updateStatus (devices);

    if (plan.wantedChanged && onWantedChanged)
        onWantedChanged();
    if ((statusChanged || plan.wantedChanged) && onStatusChanged)
        onStatusChanged();
}

void MidiInputRouter::updateStatus (const juce::Array<juce::MidiDeviceInfo>& devices)
{
    cachedStatus.clear();
    for (const auto& name : wanted)
    {
        DeviceStatus st;
        st.name = name;
        for (const auto& d : devices)
            if (d.name == name)
            {
                st.present = true;
                st.enabled = st.enabled || deviceManager.isMidiInputDeviceEnabled (d.identifier);
            }
        cachedStatus.push_back (st);
    }
}

bool MidiInputRouter::isAnyWantedDisconnected() const
{
    for (const auto& s : getStatus())
        if (! (s.present && s.enabled))
            return true;
    return false;
}

juce::String MidiInputRouter::getSummary() const
{
    const auto status = getStatus();
    if (status.empty())
        return "MIDI: no input";

    // prefer showing the foot controller
    for (const auto& s : status)
        if (s.name.containsIgnoreCase ("FBV"))
            return juce::String ("FBV: ") + (s.present && s.enabled ? "connected" : "DISCONNECTED");

    int connected = 0;
    for (const auto& s : status)
        if (s.present && s.enabled)
            ++connected;
    return "MIDI: " + juce::String (connected) + "/" + juce::String ((int) status.size()) + " connected";
}
} // namespace lm
