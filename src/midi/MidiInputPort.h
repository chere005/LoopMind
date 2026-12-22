#pragma once

#include <juce_audio_devices/juce_audio_devices.h>
#include <functional>
#include <memory>

namespace lm
{
/** One open MIDI input, with its name and identifier.

    juce::MidiInput clears its insides first and only then waits for the message being delivered,
    so a callback that asks its MidiInput for a name or identifier can crash while the input
    closes. The receiver gets this port instead, whose name never changes, and the input is
    stopped before it goes: stop() returns once the message being delivered is done, and lets no
    other in. Opened and destroyed on the message thread; the receiver runs on MIDI threads. */
class MidiInputPort final : private juce::MidiInputCallback
{
public:
    using Receiver = std::function<void (const MidiInputPort&, const juce::MidiMessage&)>;

    /** Opens and starts an input. Null when it cannot be opened. */
    static std::unique_ptr<MidiInputPort> open (const juce::MidiDeviceInfo& device, Receiver receiver)
    {
        std::unique_ptr<MidiInputPort> port (new MidiInputPort (device, std::move (receiver)));
        port->input = juce::MidiInput::openDevice (device.identifier, port.get());
        if (port->input == nullptr)
            return {};
        port->input->start();
        return port;
    }

    ~MidiInputPort() override
    {
        if (input != nullptr)
            input->stop();
    }

    const juce::String name, identifier;

private:
    MidiInputPort (const juce::MidiDeviceInfo& device, Receiver r)
        : name (device.name), identifier (device.identifier), receiver (std::move (r)) {}

    void handleIncomingMidiMessage (juce::MidiInput*, const juce::MidiMessage& message) override
    {
        receiver (*this, message);
    }

    const Receiver receiver;
    std::unique_ptr<juce::MidiInput> input;   // last: gone before anything its callback uses

    JUCE_DECLARE_NON_COPYABLE (MidiInputPort)
};
} // namespace lm
