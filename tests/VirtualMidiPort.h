#pragma once

#include <juce_core/juce_core.h>
#include <memory>

namespace lmtest
{
/** A MIDI input made by this process (a CoreMIDI source). Null where the system has none to
    offer (Windows, or no MIDI server). */
class VirtualMidiPort
{
public:
    static std::unique_ptr<VirtualMidiPort> create (const juce::String& name);
    virtual ~VirtualMidiPort() = default;
    /** Runs the system's change messages, which refresh JUCE's cached device list. */
    virtual void settle() = 0;
    /** Takes the port out of every list from now on, so that no other app picks it up. JUCE's
        cached list keeps it until the next settle(): call this once JUCE has listed it. */
    virtual void hide() = 0;
    virtual void send (const void* data, int size) = 0;
};
} // namespace lmtest
