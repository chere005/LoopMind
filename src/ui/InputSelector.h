#pragma once

#include "../engine/Types.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
inline bool inputRouteAvailable (const juce::StringArray& names, const juce::BigInteger& active,
                                 int channel, bool stereo)
{
    const auto count = std::min (names.size(), kMaxDeviceChannels);
    return channel >= 0 && channel < count && active[channel]
           && (! stereo || (channel + 1 < count && active[channel + 1]));
}

inline juce::String inputRouteLabel (const juce::StringArray& names, const juce::BigInteger& active,
                                    int channel, bool stereo)
{
    if (channel < 0 || channel >= kMaxDeviceChannels)
        return "Input unavailable";

    auto label = "In " + juce::String (channel + 1);
    if (stereo)
        label += "/" + juce::String (channel + 2);
    if (channel < names.size() && names[channel].isNotEmpty())
    {
        label += "  " + names[channel];
        if (stereo && channel + 1 < names.size() && names[channel + 1].isNotEmpty())
            label += " / " + names[channel + 1];
    }
    if (! inputRouteAvailable (names, active, channel, stereo))
        label += " (off)";
    return label;
}

inline void populateInputSelector (juce::ComboBox& combo, const juce::StringArray& names,
                                   const juce::BigInteger& active)
{
    combo.hidePopup();
    combo.clear (juce::dontSendNotification);
    const auto count = std::min (names.size(), kMaxDeviceChannels);
    const auto isSpdif = [&names] (int channel)
    {
        return names[channel].removeCharacters (" /-_.").containsIgnoreCase ("spdif");
    };

    enum class Group { mono, stereo, spdif };
    const auto addGroup = [&] (const juce::String& heading, Group group)
    {
        const auto digital = group == Group::spdif;
        bool hasItems = false;
        const auto addOption = [&] (int channel, bool stereo)
        {
            if (! hasItems)
            {
                combo.addSectionHeading (heading);
                hasItems = true;
            }
            const auto id = channel * 2 + (stereo ? 2 : 1);
            combo.addItem (inputRouteLabel (names, active, channel, stereo), id);
            combo.setItemEnabled (id, inputRouteAvailable (names, active, channel, stereo));
        };

        if (group != Group::stereo)
            for (int channel = 0; channel < count; ++channel)
                if (isSpdif (channel) == digital)
                    addOption (channel, false);

        if (group != Group::mono)
            for (int channel = 0; channel + 1 < count; ++channel)
                if ((isSpdif (channel) && isSpdif (channel + 1)) == digital)
                    addOption (channel, true);
    };

    addGroup ("Mono inputs", Group::mono);
    addGroup ("Stereo pairs", Group::stereo);
    addGroup ("S/PDIF inputs", Group::spdif);
}
} // namespace lm
