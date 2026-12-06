#pragma once

#include <juce_core/juce_core.h>
#include <array>
#include <cstring>

namespace lm
{
/** Drops copies of a MIDI message that one USB device delivers on more than one of its
    ports.

    The FBV Shortboard MkII shows up on Windows as four inputs ("FBV Shortboard Mk II",
    "MIDIIN2 (FBV Shortboard Mk II)", ...), and FBV Control can send a switch to any of
    them. With every port enabled, a message that reaches the computer twice would fire a
    toggle or a rec/play/overdub cycle twice, which cancels it out. A message is a copy when
    a different port of the same device (same name once the Windows "MIDIINn (...)" wrapper
    and a trailing port number are removed) delivered the same bytes within `windowMs`.
    Repeats from the same port and anything from other devices always pass.

    Called from MIDI device threads, never from the audio thread; not thread safe by itself
    (MidiInputRouter holds a lock around it). Pure logic, so it is tested offline. */
class MidiDuplicateFilter
{
public:
    static constexpr double kDefaultWindowMs = 15.0;

    explicit MidiDuplicateFilter (double windowMs = kDefaultWindowMs) : window (windowMs) {}

    /** The device a port belongs to: "MIDIIN3 (FBV Shortboard Mk II)" -> "FBV Shortboard Mk II";
        "FBV Shortboard Mk II Port 2" or "... MIDI 2" -> "FBV Shortboard Mk II";
        "MiniLab37 MIDI" / "MiniLab37 DAW" / "Minilab3 MCU/HUI" -> "MiniLab37" / "Minilab3". */
    static juce::String deviceOf (const juce::String& portName)
    {
        auto name = portName.trim();
        if (name.startsWithIgnoreCase ("MIDIIN") || name.startsWithIgnoreCase ("MIDIOUT"))
        {
            const auto open = name.indexOfChar ('(');
            const auto number = open > 0 ? name.substring (name.startsWithIgnoreCase ("MIDIIN") ? 6 : 7, open).trim() : juce::String();
            if (open > 0 && name.endsWithChar (')') && number.isNotEmpty() && number.containsOnly ("0123456789"))
                name = name.substring (open + 1, name.length() - 1).trim();
        }

        for (const auto* suffix : { " Port", " MIDI" })
        {
            const auto at = name.lastIndexOfIgnoreCase (suffix);
            if (at > 0)
            {
                const auto number = name.substring (at + (int) std::strlen (suffix)).trim();
                if (number.isNotEmpty() && number.containsOnly ("0123456789"))
                {
                    name = name.substring (0, at).trim();
                    break;
                }
            }
        }

        // a trailing port role ("MiniLab37 MIDI", "MiniLab37 DAW", "Minilab3 MCU/HUI", "... ALV",
        // "... DIN THRU") is not part of the device name: every port of one unit is one device
        for (const auto* role : { " MIDI", " DAW", " MCU/HUI", " MCU", " HUI", " ALV", " DIN THRU" })
        {
            const auto len = (int) std::strlen (role);
            if (name.length() > len && name.endsWithIgnoreCase (role))
            {
                name = name.dropLastCharacters (len).trim();
                break;
            }
        }
        return name;
    }

    /** Returns false if the message is a copy that must be dropped. `port` identifies the
        input (its identifier), `portName` its display name, `nowMs` a monotonic clock. */
    bool accept (const juce::String& port, const juce::String& portName,
                 const uint8_t* data, int size, double nowMs) noexcept
    {
        if (data == nullptr || size <= 0)
            return true;

        Item item;
        item.port = port.hashCode64();
        item.device = deviceOf (portName).toLowerCase().hashCode64();
        item.size = (uint8_t) juce::jmin (size, (int) item.bytes.size());
        std::memcpy (item.bytes.data(), data, item.size);
        item.time = nowMs;
        const bool comparable = size <= (int) item.bytes.size();

        if (comparable)
            for (const auto& seen : recent)
                if (seen.size == item.size && seen.device == item.device && seen.port != item.port
                     && nowMs - seen.time >= 0.0 && nowMs - seen.time <= window
                     && std::memcmp (seen.bytes.data(), item.bytes.data(), item.size) == 0)
                    return false;

        recent[next] = item;
        next = (next + 1) % recent.size();
        return true;
    }

private:
    struct Item
    {
        juce::int64 port = 0, device = 0;
        std::array<uint8_t, 8> bytes {};
        uint8_t size = 0;
        double time = -1.0e12;
    };

    double window;
    std::array<Item, 32> recent {};
    size_t next = 0;
};
} // namespace lm
