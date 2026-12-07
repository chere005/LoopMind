#pragma once

#include "PedalboardLive.h"
#include "midi/MidiDuplicateFilter.h"

#include <mutex>

#include <juce_audio_devices/juce_audio_devices.h>

namespace lm
{
/** The plugin opening the FBV's MIDI input itself (every port whose name has "FBV"), so it answers
    whichever track is selected in the DAW. One per process, shared by every instance that listens:
    opened when the first one asks, closed when the last one lets go. CoreMIDI shares ports, so the
    DAW still gets the FBV; on Windows a port is exclusive and the instance listens to host MIDI
    instead (the editor's toggle is off by default there). What arrives goes to the LIVE instance's
    inbox only (PedalboardLive::deliverDirect). */
class PedalboardFbvPort : private juce::MidiInputCallback, private juce::Timer
{
public:
    static PedalboardFbvPort& shared();

    /** Message thread. `listener` is any unique token of the instance (its handle id). */
    void listen (int listener, bool on);
    /** How many FBV ports are open now (the editor says "FBV connected"). */
    int openPorts() const noexcept { return open.load(); }
    juce::StringArray openPortNames() const;
    /** FBV ports that exist at the last scan, and how many opens failed (openDevice returned null). */
    int foundPorts() const noexcept { return found.load(); }
    int failedOpens() const noexcept { return failed.load(); }
    bool listening() const noexcept { return ! listeners.empty(); }

private:
    PedalboardFbvPort() = default;
    ~PedalboardFbvPort() override;
    void handleIncomingMidiMessage (juce::MidiInput*, const juce::MidiMessage&) override;
    void timerCallback() override;
    void rescan();
    void closeAll();

    std::vector<int> listeners;
    std::vector<std::unique_ptr<juce::MidiInput>> inputs;
    juce::StringArray names, lastWanted;
    std::atomic<int> open { 0 }, found { 0 }, failed { 0 };
    std::mutex duplicateLock;               // MIDI device threads
    MidiDuplicateFilter duplicates;         // one USB board shows several ports on Windows
};
} // namespace lm
