#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
/** Shared palette: dark, high contrast, readable from a few feet away. */
namespace Palette
{
    const juce::Colour background   { 0xff121418 };
    const juce::Colour panel        { 0xff1b1e24 };
    const juce::Colour panelLight   { 0xff252932 };
    const juce::Colour cellEmpty    { 0xff23272e };
    const juce::Colour text         { 0xffe8eaed };
    const juce::Colour textDim      { 0xff8b919c };
    const juce::Colour recording    { 0xffe5484d };
    const juce::Colour playing      { 0xff30a46c };
    const juce::Colour overdubbing  { 0xfff5a524 };
    const juce::Colour stopped      { 0xff3e6fa8 };
    const juce::Colour selected     { 0xffffd60a };
    const juce::Colour accent       { 0xff4aa3ff };
}

class LoopMindLookAndFeel : public juce::LookAndFeel_V4
{
public:
    LoopMindLookAndFeel();

    void drawButtonBackground (juce::Graphics&, juce::Button&, const juce::Colour& backgroundColour,
                               bool isMouseOverButton, bool isButtonDown) override;
    juce::Font getTextButtonFont (juce::TextButton&, int buttonHeight) override;
    juce::Font getComboBoxFont (juce::ComboBox&) override;
    juce::Font getLabelFont (juce::Label&) override;
    juce::Font getPopupMenuFont() override;
};
} // namespace lm
