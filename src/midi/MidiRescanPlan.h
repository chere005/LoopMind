#pragma once

#include <juce_core/juce_core.h>
#include <vector>

namespace lm
{
/** One MIDI input as seen by a device scan. */
struct MidiDeviceSeen
{
    juce::String name, identifier;
    bool enabled = false;
};

/** What MidiInputRouter should do after a scan. Pure logic (no devices), so it is unit
    tested offline. */
struct MidiRescanPlan
{
    juce::StringArray wanted;        // device names the user wants open (persisted)
    bool wantedChanged = false;
    juce::StringArray enable;        // identifiers to open
    juce::StringArray reopen;        // identifiers to close and open again (dead handle)
    juce::StringArray disable;       // identifiers to close (device gone)
};

/** Decide the actions for one scan.

    Devices are wanted by name (Windows may give a replugged device a new identifier), but
    enable state is per identifier, so every decision is made per name:
      - a wanted device that shows up under a new identifier, or comes back after being
        absent, is opened (and the dead handle of its old identifier closed);
      - a wanted device whose same identifier was enabled at the previous scan and is now
        disabled was disabled by the user: the name leaves the wanted list only when no
        device of that name is still enabled (two same-named devices do not fight);
      - a wanted device that is present but closed, with no other port of its name open, failed
        to open: it is tried again when the device list changed (`listChanged`, or other
        identifiers than at the last scan), not at every scan;
      - `forceReopen` (resume from sleep, or a device-list change) reopens every wanted,
        enabled device, because its handle may be dead even though nothing looks changed. */
inline MidiRescanPlan planMidiRescan (const std::vector<MidiDeviceSeen>& now,
                                      const std::vector<MidiDeviceSeen>& last,
                                      bool hadScan,
                                      const juce::StringArray& wantedBefore,
                                      bool forceReopen,
                                      bool listChanged = false)
{
    MidiRescanPlan plan;
    plan.wanted = wantedBefore;

    auto findLast = [&last] (const juce::String& id) -> const MidiDeviceSeen*
    {
        for (const auto& d : last)
            if (d.identifier == id)
                return &d;
        return nullptr;
    };

    auto isPresent = [&now] (const juce::String& id)
    {
        for (const auto& d : now)
            if (d.identifier == id)
                return true;
        return false;
    };

    listChanged = listChanged || now.size() != last.size();
    for (const auto& d : now)
        listChanged = listChanged || findLast (d.identifier) == nullptr;

    juce::StringArray names;
    for (const auto& d : now)
        names.addIfNotAlreadyThere (d.name);

    for (const auto& name : names)
    {
        bool anyEnabledNow = false, userDisabled = false, willBeEnabled = false;
        for (const auto& d : now)
            if (d.name == name && d.enabled)
                anyEnabledNow = true;

        if (anyEnabledNow && ! plan.wanted.contains (name))
            plan.wanted.add (name);   // the user enabled it in the settings

        if (! plan.wanted.contains (name))
            continue;

        for (const auto& d : now)
        {
            if (d.name != name)
                continue;

            const auto* prev = hadScan ? findLast (d.identifier) : nullptr;
            if (d.enabled)
            {
                willBeEnabled = true;
                if (hadScan && (prev == nullptr || forceReopen))
                    plan.reopen.add (d.identifier);   // back after a replug / resume: handle is dead
            }
            else if (prev != nullptr && prev->enabled)
            {
                userDisabled = true;                  // same identifier, was open, now closed: the user did it
            }
            else if (prev != nullptr && (anyEnabledNow || ! listChanged))
            {
                // closed at the last scan too: one of two same-named devices the user closed, or a
                // port that failed to open, which waits for the next change of the list
            }
            else
            {
                plan.enable.add (d.identifier);       // new identifier, first scan, came back, or another try
                willBeEnabled = true;
            }
        }

        if (userDisabled && ! willBeEnabled)
            plan.wanted.removeString (name);
    }

    // close the dead handles of devices that disappeared
    for (const auto& d : last)
        if (d.enabled && ! isPresent (d.identifier))
            plan.disable.addIfNotAlreadyThere (d.identifier);

    plan.wantedChanged = plan.wanted != wantedBefore;
    return plan;
}
} // namespace lm
