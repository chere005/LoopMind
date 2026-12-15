#pragma once

#include <juce_core/juce_core.h>
#include <array>
#include <functional>

namespace lm::audio
{
/** What one device change has to say, on the single status line. An unplug can bring three texts
    within a second (the Input FX input is missing, the clips were converted, the interface was
    lost), and a later one must not hide the earlier ones. The input note is asked for again at
    every message, so none carries one from the device before. Message thread. */
class DeviceStatus
{
public:
    struct Hooks
    {
        /** The note about the Input FX input on the device as it is now (empty: it is there). */
        std::function<juce::String()> inputNote;
        std::function<void (const juce::String&)> show;
        std::function<double()> clock;   // milliseconds
    };
    static constexpr double kShownMs = 5000.0;   // as long as a status message stays up

    explicit DeviceStatus (Hooks h) : hooks (std::move (h)) {}

    /** The interface was lost or is back (AudioReconnect). */
    void reconnect (const juce::String& text)   { say (0, text); }
    /** The clips were converted to the device's rate, or could not be. */
    void clipRate (const juce::String& text)    { say (1, text); }
    /** The device or its channels changed: only a missing input is worth a message. */
    void deviceChanged()
    {
        if (hooks.inputNote().isNotEmpty())
            showAll();
    }

private:
    struct Part { juce::String text; double at = 0.0; };

    void say (size_t part, const juce::String& text)
    {
        parts[part] = { text, hooks.clock() };
        showAll();
    }

    void showAll()
    {
        juce::StringArray texts;
        const auto now = hooks.clock();
        for (const auto& part : parts)
            if (part.text.isNotEmpty() && now - part.at < kShownMs)
                texts.add (part.text);
        if (const auto note = hooks.inputNote(); note.isNotEmpty())
            texts.add (note);
        hooks.show (texts.joinIntoString (" - "));
    }

    Hooks hooks;
    std::array<Part, 2> parts;
};
} // namespace lm::audio
