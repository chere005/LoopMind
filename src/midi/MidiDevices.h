#pragma once

#include "MidiDuplicateFilter.h"
#include "MidiMapping.h"

#include <juce_core/juce_core.h>
#include <vector>

namespace lm
{
/** Physical MIDI devices from OS ports. Windows lists a multi-port USB device once per
    port ("FBV Shortboard Mk II", "MIDIIN2 (FBV Shortboard Mk II)", "MIDIIN3 (...)",
    "MIDIIN4 (...)"); LoopMind listens to every port but shows the device once. Pure logic. */
namespace MidiDevices
{
    /** The device a port belongs to (case kept), e.g. "FBV Shortboard Mk II". */
    inline juce::String groupKey (const juce::String& portName) { return MidiDuplicateFilter::deviceOf (portName); }

    /** Foot-controller ports: they drive the board profile and never play instruments. */
    inline bool isBoard (const juce::String& portOrGroupName) { return isFbvDeviceName (portOrGroupName); }

    inline juce::String displayName (const juce::String& key)
    {
        if (isBoard (key) && key.containsIgnoreCase ("shortboard"))
            return "FBV Shortboard MkII";
        return key;
    }

    struct Port { juce::String name; bool present = false; bool enabled = false; };

    struct Group
    {
        juce::String key, name;
        bool board = false;
        juce::StringArray ports;
        int present = 0, enabled = 0;
        bool connected() const noexcept { return present > 0 && enabled > 0; }
    };

    inline std::vector<Group> group (const std::vector<Port>& ports)
    {
        std::vector<Group> groups;
        for (const auto& p : ports)
        {
            const auto key = groupKey (p.name);
            Group* g = nullptr;
            for (auto& existing : groups)
                if (existing.key.equalsIgnoreCase (key))
                    g = &existing;
            if (g == nullptr)
            {
                groups.push_back ({ key, displayName (key), isBoard (key), {}, 0, 0 });
                g = &groups.back();
            }
            g->ports.addIfNotAlreadyThere (p.name);
            g->present += p.present ? 1 : 0;
            g->enabled += p.present && p.enabled ? 1 : 0;
        }
        return groups;
    }
}
} // namespace lm
