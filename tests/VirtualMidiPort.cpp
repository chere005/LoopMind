#include "VirtualMidiPort.h"

#if JUCE_MAC
 #include <CoreMIDI/CoreMIDI.h>
#endif

namespace lmtest
{
#if JUCE_MAC
namespace
{
struct CoreMidiPort final : VirtualMidiPort
{
    ~CoreMidiPort() override
    {
        if (source != 0) MIDIEndpointDispose (source);
        if (client != 0) MIDIClientDispose (client);
    }

    bool open (const juce::String& name)
    {
        auto* text = name.toCFString();
        const bool made = MIDIClientCreate (text, nullptr, nullptr, &client) == noErr
                          && MIDISourceCreate (client, text, &source) == noErr;
        CFRelease (text);
        return made;
    }

    void send (const void* data, int size) override
    {
        MIDIPacketList list;
        auto* packet = MIDIPacketListInit (&list);
        if (MIDIPacketListAdd (&list, sizeof (list), packet, 0, (ByteCount) size, static_cast<const Byte*> (data)) != nullptr)
            MIDIReceived (source, &list);
    }

    void settle() override
    {
        for (int i = 0; i < 20; ++i)
            CFRunLoopRunInMode (kCFRunLoopDefaultMode, 0.01, false);
    }

    void hide() override { MIDIObjectSetIntegerProperty (source, kMIDIPropertyPrivate, 1); }

    MIDIClientRef client = 0;
    MIDIEndpointRef source = 0;
};
} // namespace

std::unique_ptr<VirtualMidiPort> VirtualMidiPort::create (const juce::String& name)
{
    auto port = std::make_unique<CoreMidiPort>();
    if (! port->open (name))
        return {};
    return port;
}
#else
std::unique_ptr<VirtualMidiPort> VirtualMidiPort::create (const juce::String&) { return {}; }
#endif
} // namespace lmtest
