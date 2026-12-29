#pragma once

#include "../engine/Engine.h"
#include "LoopMindLookAndFeel.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace lm
{
/** An instrument's performance pan (TrackParams::playPan) as a thin slider beside its value: "Pan C",
    "Pan L23", "Pan R10". */
class PlayPanSlider : public juce::Component
{
public:
    static constexpr int kHeight = 24;

    PlayPanSlider()
    {
        label.setFont (uiFont (Type::caption));
        label.setColour (juce::Label::textColourId, Palette::textDim);
        label.setBorderSize ({ 0, 2, 0, 2 });
        label.setInterceptsMouseClicks (false, false);
        addAndMakeVisible (label);
        slider.setSliderStyle (juce::Slider::LinearHorizontal);
        slider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        slider.setRange (-100.0, 100.0, 1.0);
        slider.setDoubleClickReturnValue (true, 0.0);
        slider.setColour (juce::Slider::backgroundColourId, Palette::line);
        slider.setTitle ("Pan");
        slider.setTooltip ("Recorded with the take");
        slider.setWantsKeyboardFocus (false);
        slider.onValueChange = [this]
        {
            showValue();
            if (onChange) onChange ((float) (slider.getValue() * 0.01));
        };
        addAndMakeVisible (slider);
        showValue();
    }

    /** The value the engine has now (a keyboard's knob moves it too). */
    void show (float pan)
    {
        if (slider.isMouseButtonDown())
            return;
        slider.setValue (juce::roundToInt (pan * 100.0f), juce::dontSendNotification);
        showValue();
    }

    void resized() override
    {
        auto r = getLocalBounds();
        label.setBounds (r.removeFromLeft (52));
        slider.setBounds (r);
    }

    std::function<void (float)> onChange;

private:
    void showValue()
    {
        const auto v = juce::roundToInt (Engine::snapPlayPan ((float) (slider.getValue() * 0.01)) * 100.0f);
        label.setText (v == 0 ? juce::String ("Pan C") : (v < 0 ? "Pan L" : "Pan R") + juce::String (std::abs (v)), juce::dontSendNotification);
    }

    juce::Label label;
    juce::Slider slider;
};
} // namespace lm
