#pragma once

#include "MidiRescanPlan.h"
#include "../engine/Engine.h"

#include <juce_audio_devices/juce_audio_devices.h>
#include <functional>

namespace lm
{
/** Feeds every enabled MIDI input into the engine's lock-free MIDI queue, and keeps the
    devices the user wants open.

    Class-compliant USB MIDI devices (e.g. the Line 6 FBV Shortboard MkII) can disappear
    after sleep/resume or a replug on Windows. The router rescans when the OS reports a
    device-list change, and on a 2 s timer as a fallback. A device that came back (also
    one that came back between two polls, and every wanted device after a resume, whose
    handles may be dead) is reopened. Devices are remembered by name, since Windows
    identifiers can change when a device is replugged into another port; see
    planMidiRescan() for the rules. */
class MidiInputRouter : private juce::MidiInputCallback,
                        private juce::Timer
{
public:
    MidiInputRouter (juce::AudioDeviceManager& dm, Engine& e);
    ~MidiInputRouter() override;

    /** Start routing. `wantedNames` from settings; if `enableAllIfEmpty`, every device
        present is enabled on first run. */
    void start (const juce::StringArray& wantedNames, bool enableAllIfEmpty);

    struct DeviceStatus
    {
        juce::String name;
        bool present = false;
        bool enabled = false;
    };

    std::vector<DeviceStatus> getStatus() const { return cachedStatus; }  // refreshed by each rescan
    juce::StringArray getWantedNames() const { return wanted; }
    juce::String getSummary() const;          // short text for the transport bar
    bool isAnyWantedDisconnected() const;

    void rescanNow() { rescan(); }

    std::function<void()> onWantedChanged;    // persist settings
    std::function<void()> onStatusChanged;    // refresh UI

private:
    void handleIncomingMidiMessage (juce::MidiInput*, const juce::MidiMessage&) override;
    void timerCallback() override;
    void rescan();

    juce::AudioDeviceManager& deviceManager;
    Engine& engine;
    juce::StringArray wanted;                // device names
    std::vector<MidiDeviceSeen> lastScan;    // devices (and enable state) at the previous scan
    bool hadScan = false;
    bool forceReopen = false;
    juce::uint32 lastTick = 0;
    std::vector<DeviceStatus> cachedStatus;
    juce::MidiDeviceListConnection listConnection;
    void updateStatus (const juce::Array<juce::MidiDeviceInfo>& devices);
};
} // namespace lm
