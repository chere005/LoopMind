#include "LoopMindLookAndFeel.h"
#include "LoopMindAssets.h"

namespace lm
{
juce::Colour Palette::track (int index)
{
    constexpr juce::uint32 colours[] { 0xff5b8cff, 0xffa78bfa, 0xff34d3c9, 0xfff59e6b };
    return juce::Colour (colours[index % 4]);
}

juce::Font uiFont (float height, bool strong)
{
    static const auto regular = juce::Typeface::createSystemTypefaceFor (LoopMindAssets::InterRegular_ttf,
                                                                        LoopMindAssets::InterRegular_ttfSize);
    static const auto semibold = juce::Typeface::createSystemTypefaceFor (LoopMindAssets::InterSemiBold_ttf,
                                                                         LoopMindAssets::InterSemiBold_ttfSize);
    return juce::Font (juce::FontOptions (strong ? semibold : regular).withHeight (height));
}

juce::Font monoFont (float height)
{
    static const auto mono = juce::Typeface::createSystemTypefaceFor (LoopMindAssets::JetBrainsMonoRegular_ttf,
                                                                     LoopMindAssets::JetBrainsMonoRegular_ttfSize);
    return juce::Font (juce::FontOptions (mono).withHeight (height));
}

LoopMindLookAndFeel::LoopMindLookAndFeel()
{
    setDefaultSansSerifTypeface (uiFont (14.0f).getTypefacePtr());
    auto scheme = getDarkColourScheme();
    scheme.setUIColour (ColourScheme::windowBackground, Palette::background);
    scheme.setUIColour (ColourScheme::widgetBackground, Palette::panelLight);
    scheme.setUIColour (ColourScheme::menuBackground, Palette::panel);
    scheme.setUIColour (ColourScheme::outline, Palette::line);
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
    setColour (juce::ComboBox::outlineColourId, Palette::line);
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
    const auto radius = b.getComponentID() == "transport-play" ? r.getHeight() * 0.5f : 6.0f;
    g.fillRoundedRectangle (r, radius);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (r, radius, 1.0f);
}

juce::Font LoopMindLookAndFeel::getTextButtonFont (juce::TextButton& button, int h)
{
    if (button.getComponentID() == "compact-control")
        return uiFont (juce::jlimit (12.0f, 14.0f, (float) h * 0.58f), true);
    return uiFont (juce::jmin (18.0f, (float) h * 0.56f), true);
}

juce::Font LoopMindLookAndFeel::getComboBoxFont (juce::ComboBox& c)
{
    return uiFont (juce::jmin (17.0f, (float) c.getHeight() * 0.58f));
}

juce::Font LoopMindLookAndFeel::getLabelFont (juce::Label& l)
{
    return l.getFont();
}

juce::Font LoopMindLookAndFeel::getPopupMenuFont()
{
    return uiFont (18.0f);
}
} // namespace lm
