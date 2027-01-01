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

/** The type scale. Use these, not literals: the look stays consistent and text stays readable at a distance.
    Sizes are pixel heights. Text is never set below `minimumUi` / `minimumMono` (uiFont and monoFont clamp);
    when a label does not fit, give it room, shorten it or drop it, never squash it (see `minimumScale`). */
namespace Type
{
    constexpr float minimumUi   = 11.0f;   // the hard floor for Inter text
    constexpr float minimumMono = 11.0f;   // the hard floor for JetBrains Mono (numbers and codes)
    constexpr float minimumScale = 0.85f;  // lowest drawFittedText horizontal scale: JUCE ellipsizes beyond it

    constexpr float caption  = 12.0f;      // footers, hints, badges, key caps, scale numbers
    constexpr float small    = 13.0f;      // secondary text, knob labels, list rows
    constexpr float body     = 15.0f;      // default text, buttons, names
    constexpr float label    = 17.0f;      // prominent names, headings of panels
    constexpr float title    = 22.0f;      // view titles
    constexpr float headline = 30.0f;      // big status words

    // Deliberate display sizes, readable across a stage.
    constexpr float displayClock   = 23.0f; // transport time readout (mono)
    constexpr float displayBpm     = 40.0f; // metronome time signature (mono)
    constexpr float displayTunerNote = 104.0f; // tuner note (mono)
}

/** Inter (regular, or semibold when `strong`) and JetBrains Mono, clamped to the minimum size. */
juce::Font uiFont (float height, bool strong = false);
juce::Font monoFont (float height);

/** Text fitted into `area` on up to `maxLines` lines. When it is too wide JUCE ellipsizes it after squeezing
    the glyphs by at most Type::minimumScale: raw drawFittedText leaves the squeeze unlimited (its default
    scale of 0), so every fitted text in the UI goes through here (the SourceText test enforces it). */
void drawFitted (juce::Graphics&, const juce::String& text, juce::Rectangle<int> area,
                 juce::Justification, int maxLines = 1);
void drawFitted (juce::Graphics&, const juce::String& text, int x, int y, int width, int height,
                 juce::Justification, int maxLines = 1);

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
    void drawButtonText (juce::Graphics&, juce::TextButton&, bool isMouseOverButton, bool isButtonDown) override;
    /** Whether drawButtonText has to shorten the button's text (layout checks). */
    bool isTextCut (juce::TextButton&);
    void drawToggleButton (juce::Graphics&, juce::ToggleButton&, bool isMouseOverButton, bool isButtonDown) override;
    void drawLabel (juce::Graphics&, juce::Label&) override;
    juce::Font getTextButtonFont (juce::TextButton&, int buttonHeight) override;
    juce::Font getComboBoxFont (juce::ComboBox&) override;
    juce::Font getLabelFont (juce::Label&) override;
    juce::Font getPopupMenuFont() override;
};
} // namespace lm
