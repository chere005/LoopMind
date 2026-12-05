#include "LoopMindLookAndFeel.h"

namespace lm
{
LoopMindLookAndFeel::LoopMindLookAndFeel()
{
    auto scheme = getDarkColourScheme();
    scheme.setUIColour (ColourScheme::windowBackground, Palette::background);
    scheme.setUIColour (ColourScheme::widgetBackground, Palette::panelLight);
    scheme.setUIColour (ColourScheme::menuBackground, Palette::panel);
    scheme.setUIColour (ColourScheme::outline, Palette::panelLight.brighter (0.2f));
    scheme.setUIColour (ColourScheme::defaultText, Palette::text);
    scheme.setUIColour (ColourScheme::defaultFill, Palette::accent);
    scheme.setUIColour (ColourScheme::highlightedText, juce::Colours::white);
    scheme.setUIColour (ColourScheme::highlightedFill, Palette::accent.withAlpha (0.6f));
    scheme.setUIColour (ColourScheme::menuText, Palette::text);
    setColourScheme (scheme);

    setColour (juce::TextButton::buttonColourId, Palette::panelLight);
    setColour (juce::TextButton::buttonOnColourId, Palette::accent.darker (0.2f));
    setColour (juce::TextButton::textColourOffId, Palette::text);
    setColour (juce::TextButton::textColourOnId, juce::Colours::white);
    setColour (juce::ComboBox::backgroundColourId, Palette::panelLight);
    setColour (juce::ComboBox::outlineColourId, Palette::panelLight.brighter (0.15f));
    setColour (juce::Slider::thumbColourId, Palette::accent);
    setColour (juce::Slider::trackColourId, Palette::accent.withAlpha (0.6f));
    setColour (juce::Slider::backgroundColourId, Palette::panelLight);
    setColour (juce::Slider::rotarySliderFillColourId, Palette::accent);
    setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    setColour (juce::Label::textColourId, Palette::text);
    setColour (juce::TabbedButtonBar::tabTextColourId, Palette::textDim);
    setColour (juce::TabbedButtonBar::frontTextColourId, Palette::text);
    setColour (juce::ResizableWindow::backgroundColourId, Palette::background);
    setColour (juce::DocumentWindow::backgroundColourId, Palette::background);
}

void LoopMindLookAndFeel::drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour& bg,
                                                bool over, bool down)
{
    auto r = b.getLocalBounds().toFloat().reduced (1.0f);
    auto c = bg;
    if (down)      c = c.brighter (0.25f);
    else if (over) c = c.brighter (0.1f);
    g.setColour (c);
    g.fillRoundedRectangle (r, 5.0f);
}

juce::Font LoopMindLookAndFeel::getTextButtonFont (juce::TextButton&, int h)
{
    return juce::Font (juce::FontOptions (juce::jmin (17.0f, (float) h * 0.55f), juce::Font::bold));
}

juce::Font LoopMindLookAndFeel::getComboBoxFont (juce::ComboBox& c)
{
    return juce::Font (juce::FontOptions (juce::jmin (16.0f, (float) c.getHeight() * 0.6f)));
}

juce::Font LoopMindLookAndFeel::getLabelFont (juce::Label& l)
{
    return l.getFont();
}

juce::Font LoopMindLookAndFeel::getPopupMenuFont()
{
    return juce::Font (juce::FontOptions (17.0f));
}
} // namespace lm
