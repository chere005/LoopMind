#pragma once

#include "MidiDevices.h"
#include "MidiDuplicateFilter.h"
#include "MidiInputPort.h"
#include "MidiRescanPlan.h"
#include "../engine/Engine.h"

#include <juce_audio_devices/juce_audio_devices.h>
#include <functional>
#include <mutex>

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
    planMidiRescan() for the rules.

    A device with several ports (the FBV has four) may deliver one message on more than one
    of them; MidiDuplicateFilter drops the copies before they reach the engine.

    Routing by device: FBV ports feed the board (Engine::pushMidi, the LoopMind profile);
    every other device is a keyboard controller and feeds Engine::pushKeyboardMidi (pads,
    faders / knobs, instrument notes), so keys never fire board actions and the board never
    plays notes. A device never seen before is enabled automatically when plugged in. */
class MidiInputRouter : private juce::Timer
{
public:
    explicit MidiInputRouter (Engine& e);
    ~MidiInputRouter() override;

    /** Start routing. `wantedNames` from settings; if `enableAllIfEmpty`, every device
        present is enabled on first run. */
    void start (const juce::StringArray& wantedNames, bool enableAllIfEmpty,
                const juce::StringArray& knownNames = {});

    struct DeviceStatus
    {
        juce::String name;
        bool present = false;
        bool enabled = false;
    };

    std::vector<DeviceStatus> getStatus() const { return cachedStatus; }  // refreshed by each rescan
    juce::StringArray getWantedNames() const { return wanted; }
    /** Every port name ever seen (persisted): a name not in it is new and gets enabled. */
    juce::StringArray getKnownNames() const { return known; }

    /** Physical devices (ports of one device grouped): present ones and wanted absent ones. */
    std::vector<MidiDevices::Group> getDeviceGroups() const;
    /** Enable / disable every port of a device group. */
    void setGroupEnabled (const juce::String& groupKey, bool enabled);
    /** Connected keyboard controllers (every non-board device group). */
    std::vector<MidiDevices::Group> getKeyboards() const;
    juce::String getSummary() const;          // short text for the transport bar
    bool isAnyWantedDisconnected() const;
    /** Wanted inputs that are present and open. */
    juce::StringArray getConnectedNames() const;

    void rescanNow() { rescan(); }

    /** Counts messages from an FBV port that no mapping (nor the built-in LoopMind profile)
        understands: the board is not on the LoopMind preset. The UI shows fbvPresetHint(). */
    uint32_t getUnmappedFbvCount() const noexcept { return unmappedFbv.load(); }

    std::function<void()> onWantedChanged;    // persist settings
    std::function<void()> onStatusChanged;    // refresh UI

private:
    void receive (const MidiInputPort&, const juce::MidiMessage&);   // MIDI threads, one at a time
    bool isOpen (const juce::String& identifier) const;
    void setOpen (const juce::MidiDeviceInfo& device, bool shouldBeOpen);
    void timerCallback() override;
    void rescan (bool listChanged = false);

    Engine& engine;
    juce::StringArray wanted;                // device names
    juce::StringArray known;                 // every port name seen (hot-plug: new = enable)
    std::vector<MidiDeviceSeen> lastScan;    // devices (and enable state) at the previous scan
    bool hadScan = false;
    bool forceReopen = false;
    juce::uint32 lastTick = 0;
    std::vector<DeviceStatus> cachedStatus;
    std::mutex receiveLock;                // MIDI device threads
    MidiDuplicateFilter duplicates;
    std::atomic<uint32_t> unmappedFbv { 0 };
    juce::MidiDeviceListConnection listConnection;
    void updateStatus (const juce::Array<juce::MidiDeviceInfo>& devices);

    /** The open inputs. Not through an audio device manager: JUCE rewrites the app's "explicit
        choice" from whatever runs each time that one opens or closes a MIDI input, so a fallback
        would become the chosen interface and be saved; and see MidiInputPort. Last: closed
        before anything receive() uses goes. */
    std::vector<std::unique_ptr<MidiInputPort>> inputs;
};
} // namespace lm
