#pragma once

#include "../engine/VolumeLaw.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
/** A track volume control: the slider's value is the fader position 0..1 of VolumeLaw
    (0 dB in the middle, +12 dB at the top, silence at the bottom). Double-click returns
    to 0 dB; the text (text box or drag popup) reads in dB. */
inline juce::String trackVolumeText (double position)
{
    const auto gain = VolumeLaw::faderToGain (position);
    if (gain <= 1.0e-6f)
        return juce::String::fromUTF8 ("\xe2\x88\x92\xe2\x88\x9e");
    const auto db = juce::Decibels::gainToDecibels (gain, -200.0f);
    return (db > 0.05f ? "+" : "") + juce::String (std::abs (db) < 0.05f ? 0.0f : db, 1) + " dB";
}

inline void configureTrackVolumeSlider (juce::Slider& slider)
{
    slider.setRange (0.0, 1.0);
    slider.setDoubleClickReturnValue (true, VolumeLaw::kUnityPosition);
    slider.textFromValueFunction = [] (double position) { return trackVolumeText (position); };
    slider.valueFromTextFunction = [] (const juce::String& text)
    {
        if (text.contains (juce::String::fromUTF8 ("\xe2\x88\x9e")) || text.containsIgnoreCase ("inf"))
            return 0.0;
        return VolumeLaw::gainToFader (juce::Decibels::decibelsToGain (text.getFloatValue(), -200.0f));
    };
    slider.updateText();
}
} // namespace lm
