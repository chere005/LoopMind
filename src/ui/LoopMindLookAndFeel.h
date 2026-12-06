#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
/** Shared palette: dark, high contrast, readable from a few feet away. */
namespace Palette
{
    inline const juce::Colour background   { 0xff0b0c0f };
    inline const juce::Colour panel        { 0xff121419 };
    inline const juce::Colour panelLight   { 0xff171a20 };
    inline const juce::Colour cellEmpty    { 0xff15171c };
    inline const juce::Colour line         { 0xff23262f };
    inline const juce::Colour text         { 0xffe8eaf0 };
    inline const juce::Colour textDim      { 0xffa3a9b8 };
    inline const juce::Colour textQuiet    { 0xff8a90a0 };
    inline const juce::Colour recording    { 0xffff4d5e };
    inline const juce::Colour playing      { 0xff3ddc97 };
    inline const juce::Colour overdubbing  { 0xffffb547 };
    inline const juce::Colour stopped      { 0xff7d8597 };
    inline const juce::Colour muted        { 0xffa98bff };   // a track muted (M, a press): its loop runs on silently
    inline const juce::Colour selected     { 0xfff7f8fb };
    inline const juce::Colour accent       { 0xff5b8cff };

    juce::Colour track (int index);
}

juce::Font uiFont (float height, bool strong = false);
juce::Font monoFont (float height);

/** A button that opens a menu: its text with a small chevron, a chevron alone, or (no text)
    three dots, the "more" button that holds what is used less often. */
class MenuButton : public juce::TextButton
{
public:
    enum class Glyph { Dots, Chevron };
    explicit MenuButton (const juce::String& text = {}, Glyph glyph = Glyph::Dots);

protected:
    void paintButton (juce::Graphics&, bool isMouseOverButton, bool isButtonDown) override;

private:
    Glyph glyph;
};

/** A small downward chevron centred in `area`. */
void drawChevron (juce::Graphics&, juce::Rectangle<float> area, float thickness = 1.5f);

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
