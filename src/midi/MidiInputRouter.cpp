#include "MidiInputRouter.h"

#include <algorithm>

namespace lm
{
MidiInputRouter::MidiInputRouter (Engine& e) : engine (e)
{
}

MidiInputRouter::~MidiInputRouter()
{
    stopTimer();
    listConnection = {};
    inputs.clear();
}

void MidiInputRouter::start (const juce::StringArray& wantedNames, bool enableAllIfEmpty,
                             const juce::StringArray& knownNames)
{
    wanted = wantedNames;
    known = knownNames;
    if (known.isEmpty())
    {
        // first run with hot-plug tracking: what is plugged in now keeps the user's choice,
        // except a keyboard LoopMind has a layout for (Oxygen 49, MiniLab 37...): settings
        // from before the tracking may never have listed it, and it is what plays the keys
        for (const auto& d : juce::MidiInput::getAvailableDevices())
        {
            known.addIfNotAlreadyThere (d.name);
            if (! wanted.isEmpty() && ! MidiDevices::isBoard (d.name)
                && KeyboardLayouts::forDeviceName (MidiDevices::groupKey (d.name)) != KeyboardLayouts::kGeneric)
                wanted.addIfNotAlreadyThere (d.name);
        }
    }

    if (wanted.isEmpty() && enableAllIfEmpty)
        for (const auto& d : juce::MidiInput::getAvailableDevices())
            wanted.addIfNotAlreadyThere (d.name);

    // the OS reports removals and arrivals: a quick replug between two polls is still seen
    // as "gone, then back", so the dead handle gets reopened
    listConnection = juce::MidiDeviceListConnection::make ([this] { rescan (true); });

    rescan();
    lastTick = juce::Time::getMillisecondCounter();
    startTimer (2000);
}

bool MidiInputRouter::isOpen (const juce::String& identifier) const
{
    return std::any_of (inputs.begin(), inputs.end(), [&] (const auto& p) { return p->identifier == identifier; });
}

void MidiInputRouter::setOpen (const juce::MidiDeviceInfo& device, bool shouldBeOpen)
{
    if (shouldBeOpen == isOpen (device.identifier))
        return;
    if (! shouldBeOpen)
        inputs.erase (std::remove_if (inputs.begin(), inputs.end(), [&] (const auto& p) { return p->identifier == device.identifier; }),
                     inputs.end());
    else if (auto port = MidiInputPort::open (device, [this] (const auto& p, const auto& m) { receive (p, m); }))
        inputs.push_back (std::move (port));
}

void MidiInputRouter::receive (const MidiInputPort& source, const juce::MidiMessage& m)
{
    if (m.isActiveSense())
        return;
    const std::scoped_lock lock (receiveLock);
    const bool keyboard = ! MidiDevices::isBoard (source.name);
    // keyboards: system messages do nothing (the Oxygen MKV sends clock, start / stop and
    // system reset with its Play / Stop buttons; they must not sync or reset anything)
    // (MMC SysEx passes: the original KeyStep's Record / Play / Stop are MMC)
    if (keyboard && (m.getRawDataSize() < 1 || m.getRawData()[0] >= 0xf0))
    {
        MidiBinding mmc;
        int ignored = 0;
        if (! (m.getRawData()[0] == 0xf0 && MidiBinding::identify (m.getRawData(), m.getRawDataSize(), mmc, ignored)))
            return;
    }

    // MIDI device thread (never the audio thread): drop copies of one message delivered on
    // several ports of the same device, so a toggle or cycle fires once
    if (! duplicates.accept (source.identifier, source.name, m.getRawData(), m.getRawDataSize(),
                             juce::Time::getMillisecondCounterHiRes()))
        return;

    // the Behringer FCB1010 is on the audio interface's 5-pin MIDI In, a port with any name: its
    // switches (Program Change) and pedals (CC), on its own channel, belong to the board profile
    // (also learned bindings of them, and the control being learned for one), never to the keys
    if (keyboard
         && (engine.mapping().isFootControllerMessage (m.getRawData(), m.getRawDataSize())
             || engine.isLearningFootController (m.getRawData(), m.getRawDataSize())))
    {
        engine.pushMidi (m.getRawData(), m.getRawDataSize());
        return;
    }

    if (keyboard)
    {
        // a keyboard controller: pads, faders / knobs and notes (never the board profile).
        // All its ports are one device (one profile); the port number tells the hub which
        // port spoke (the Oxygen MKV's MIDIIN2 = its DAW / transport port). The message's own
        // time stamp (the device's timing) places it, not this callback's arrival: notes the
        // driver delivers together keep their spacing
        engine.pushKeyboardMidi (midiDeviceId (MidiDevices::groupKey (source.name)),
                                 m.getRawData(), m.getRawDataSize(), KeyboardLayouts::portNumber (source.name),
                                 m.getTimeStamp());
        return;
    }

    if (! engine.isLearning()
         && fbvPresetHint (source.name, m.getRawData(), m.getRawDataSize(), engine.mapping()).isNotEmpty())
        unmappedFbv.fetch_add (1);

    // -> lock-free queue; applied at the start of the next audio block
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

void MidiInputRouter::rescan (bool listChanged)
{
    const auto devices = juce::MidiInput::getAvailableDevices();

    // hot-plug: a device never seen before (a keyboard plugged in for the first time) is
    // enabled automatically and remembered; one the user disabled stays disabled
    bool knownChanged = false;
    for (const auto& d : devices)
        if (! known.contains (d.name))
        {
            known.add (d.name);
            wanted.addIfNotAlreadyThere (d.name);
            knownChanged = true;
        }

    // a keyboard's DAW port (the Oxygen MKV's transport buttons on MIDIIN2) is part of the
    // keyboard: open it whenever another port of that keyboard is wanted
    for (const auto& d : devices)
    {
        if (MidiDevices::isBoard (d.name) || wanted.contains (d.name))
            continue;
        const auto key = MidiDevices::groupKey (d.name);
        const auto dawPort = KeyboardLayouts::get (KeyboardLayouts::forDeviceName (key)).dawPort;
        if (dawPort <= 1 || KeyboardLayouts::portNumber (d.name) != dawPort)
            continue;
        for (const auto& name : wanted)
            if (MidiDevices::groupKey (name).equalsIgnoreCase (key))
            {
                wanted.add (d.name);
                knownChanged = true;   // persist
                break;
            }
    }

    std::vector<MidiDeviceSeen> now;
    for (const auto& d : devices)
        now.push_back ({ d.name, d.identifier, isOpen (d.identifier) });

    const auto plan = planMidiRescan (now, lastScan, hadScan, wanted, forceReopen, listChanged);
    forceReopen = false;

    bool statusChanged = false;
    const auto setOpenById = [&] (const juce::String& id, bool shouldBeOpen)
    {
        for (const auto& d : devices)
            if (d.identifier == id)
                return setOpen (d, shouldBeOpen);
        setOpen ({ {}, id }, false);   // no longer listed: it can only close
    };
    for (const auto& id : plan.disable)
        if (isOpen (id))
        {
            setOpenById (id, false);
            statusChanged = true;
        }
    for (const auto& id : plan.reopen)
    {
        setOpenById (id, false);
        setOpenById (id, true);
        statusChanged = true;
    }
    for (const auto& id : plan.enable)
    {
        setOpenById (id, true);
        statusChanged = true;
    }

    // remember the state after our own changes, so they are not mistaken for the user's
    for (auto& d : now)
        d.enabled = isOpen (d.identifier);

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

    if ((plan.wantedChanged || knownChanged) && onWantedChanged)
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
                st.enabled = st.enabled || isOpen (d.identifier);
            }
        cachedStatus.push_back (st);
    }
}

std::vector<MidiDevices::Group> MidiInputRouter::getDeviceGroups() const
{
    std::vector<MidiDevices::Port> ports;
    for (const auto& d : lastScan)
        ports.push_back ({ d.name, true, d.enabled });
    for (const auto& name : wanted)
    {
        bool present = false;
        for (const auto& d : lastScan)
            present = present || d.name == name;
        if (! present)
            ports.push_back ({ name, false, false });
    }
    return MidiDevices::group (ports);
}

std::vector<MidiDevices::Group> MidiInputRouter::getKeyboards() const
{
    std::vector<MidiDevices::Group> keys;
    for (auto& g : getDeviceGroups())
        if (! g.board && g.present > 0)
            keys.push_back (g);
    return keys;
}

void MidiInputRouter::setGroupEnabled (const juce::String& groupKey, bool enabled)
{
    for (const auto& d : juce::MidiInput::getAvailableDevices())
    {
        if (! MidiDevices::groupKey (d.name).equalsIgnoreCase (groupKey))
            continue;
        if (enabled) wanted.addIfNotAlreadyThere (d.name);
        else wanted.removeString (d.name);
        setOpen (d, enabled);
    }
    if (! enabled)
        for (int i = wanted.size(); --i >= 0;)
            if (MidiDevices::groupKey (wanted[i]).equalsIgnoreCase (groupKey))
                wanted.remove (i);
    rescan();
    if (onWantedChanged) onWantedChanged();
    if (onStatusChanged) onStatusChanged();
}

bool MidiInputRouter::isAnyWantedDisconnected() const
{
    for (const auto& s : getStatus())
        if (! (s.present && s.enabled))
            return true;
    return false;
}

juce::StringArray MidiInputRouter::getConnectedNames() const
{
    juce::StringArray names;
    for (const auto& s : getStatus())
        if (s.present && s.enabled)
            names.add (s.name);
    return names;
}

juce::String MidiInputRouter::getSummary() const
{
    // one entry per physical device (the FBV's four ports are one board)
    std::vector<MidiDevices::Group> groups;
    for (auto& g : getDeviceGroups())
        if (g.enabled > 0 || g.ports.size() > 0)
        {
            bool isWanted = false;
            for (const auto& p : g.ports)
                isWanted = isWanted || wanted.contains (p);
            if (isWanted)
                groups.push_back (g);
        }
    if (groups.empty())
        return "MIDI: no input";

    juce::String text;
    for (const auto& g : groups)
        if (g.board)
            text = juce::String ("FBV: ") + (g.connected() ? "connected" : "DISCONNECTED");
    int keys = 0, keysConnected = 0;
    for (const auto& g : groups)
        if (! g.board)
        {
            ++keys;
            keysConnected += g.connected() ? 1 : 0;
        }
    if (keys > 0)
    {
        if (text.isNotEmpty()) text << "  |  ";
        text << (keys == 1 ? "Keys: " + juce::String (keysConnected == 1 ? "connected" : "DISCONNECTED")
                           : "Keys: " + juce::String (keysConnected) + "/" + juce::String (keys));
    }
    return text;
}
} // namespace lm
