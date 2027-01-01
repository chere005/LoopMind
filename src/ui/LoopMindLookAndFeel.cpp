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
    return juce::Font (juce::FontOptions (strong ? semibold : regular).withHeight (juce::jmax (Type::minimumUi, height)));
}

juce::Font monoFont (float height)
{
    static const auto mono = juce::Typeface::createSystemTypefaceFor (LoopMindAssets::JetBrainsMonoRegular_ttf,
                                                                     LoopMindAssets::JetBrainsMonoRegular_ttfSize);
    return juce::Font (juce::FontOptions (mono).withHeight (juce::jmax (Type::minimumMono, height)));
}

void drawFitted (juce::Graphics& g, const juce::String& text, juce::Rectangle<int> area,
                 juce::Justification just, int maxLines)
{
    g.drawFittedText (text, area, just, maxLines, Type::minimumScale);
}

void drawFitted (juce::Graphics& g, const juce::String& text, int x, int y, int width, int height,
                 juce::Justification just, int maxLines)
{
    g.drawFittedText (text, x, y, width, height, just, maxLines, Type::minimumScale);
}

void drawChevron (juce::Graphics& g, juce::Rectangle<float> area, float thickness)
{
    const auto arrow = area.withSizeKeepingCentre (juce::jmin (area.getWidth(), 10.0f), juce::jmin (area.getHeight(), 5.0f));
    juce::Path chevron;
    chevron.startNewSubPath (arrow.getX(), arrow.getY());
    chevron.lineTo (arrow.getCentreX(), arrow.getBottom());
    chevron.lineTo (arrow.getRight(), arrow.getY());
    g.strokePath (chevron, juce::PathStrokeType (thickness, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
}

MenuButton::MenuButton (const juce::String& text, Glyph g) : juce::TextButton (text), glyph (g)
{
    if (text.isEmpty())
        setTitle (glyph == Glyph::Dots ? "More" : "Menu");
}

void MenuButton::paintButton (juce::Graphics& g, bool over, bool down)
{
    auto& lf = getLookAndFeel();
    lf.drawButtonBackground (g, *this, findColour (getToggleState() ? buttonOnColourId : buttonColourId), over, down);
    auto r = getLocalBounds().toFloat().reduced (8.0f, 0.0f);
    g.setColour (findColour (getToggleState() ? textColourOnId : textColourOffId).withMultipliedAlpha (isEnabled() ? 1.0f : 0.4f));
    const auto text = getButtonText();
    if (text.isEmpty() && glyph == Glyph::Dots)
    {
        const auto d = juce::jlimit (3.0f, 5.0f, r.getHeight() * 0.13f);
        for (int i = -1; i <= 1; ++i)
            g.fillEllipse (r.getCentreX() + (float) i * d * 2.2f - d * 0.5f, r.getCentreY() - d * 0.5f, d, d);
        return;
    }
    if (text.isEmpty())
    {
        drawChevron (g, r);
        return;
    }
    drawChevron (g, r.removeFromRight (10.0f));
    r.removeFromRight (4.0f);
    g.setFont (lf.getTextButtonFont (*this, getHeight()));
    drawFitted (g, text, r.toNearestInt(), juce::Justification::centred);
}

LoopMindLookAndFeel::LoopMindLookAndFeel()
{
    setDefaultSansSerifTypeface (uiFont (Type::body).getTypefacePtr());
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
    const auto radius = b.getComponentID() == "transport-play" || b.getComponentID() == "transport-return" ? r.getHeight() * 0.5f : 6.0f;
    g.fillRoundedRectangle (r, radius);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (r, radius, 1.0f);
}

static juce::Rectangle<int> buttonTextArea (const juce::TextButton& button, const juce::Font& font)
{
    const auto yIndent = juce::jmin (4, button.proportionOfHeight (0.3f));
    const auto cornerSize = juce::jmin (button.getHeight(), button.getWidth()) / 2;
    const auto fontHeight = juce::roundToInt (font.getHeight() * 0.6f);
    const auto leftIndent  = juce::jmin (fontHeight, 2 + cornerSize / (button.isConnectedOnLeft() ? 4 : 2));
    const auto rightIndent = juce::jmin (fontHeight, 2 + cornerSize / (button.isConnectedOnRight() ? 4 : 2));
    return { leftIndent, yIndent, button.getWidth() - leftIndent - rightIndent, button.getHeight() - yIndent * 2 };
}

bool LoopMindLookAndFeel::isTextCut (juce::TextButton& button)
{
    const auto font = getTextButtonFont (button, button.getHeight());
    const auto area = buttonTextArea (button, font).toFloat();
    if (area.getWidth() <= 0.0f)
        return button.getButtonText().isNotEmpty();
    juce::GlyphArrangement glyphs;
    glyphs.addFittedText (font, button.getButtonText(), area.getX(), area.getY(), area.getWidth(), area.getHeight(),
                          juce::Justification::centred, 2, Type::minimumScale);
    juce::String shown;
    for (int i = 0; i < glyphs.getNumGlyphs(); ++i)
        if (! glyphs.getGlyph (i).isWhitespace())
            shown += juce::String::charToString (glyphs.getGlyph (i).getCharacter());
    return shown != button.getButtonText().removeCharacters (" ");
}

void LoopMindLookAndFeel::drawButtonText (juce::Graphics& g, juce::TextButton& button, bool, bool)
{
    g.setFont (getTextButtonFont (button, button.getHeight()));
    g.setColour (button.findColour (button.getToggleState() ? juce::TextButton::textColourOnId
                                                            : juce::TextButton::textColourOffId)
                     .withMultipliedAlpha (button.isEnabled() ? 1.0f : 0.5f));
    if (const auto area = buttonTextArea (button, g.getCurrentFont()); area.getWidth() > 0)
        drawFitted (g, button.getButtonText(), area, juce::Justification::centred, 2);
}

void LoopMindLookAndFeel::drawToggleButton (juce::Graphics& g, juce::ToggleButton& button, bool over, bool down)
{
    const auto fontSize = juce::jlimit (Type::caption, Type::body, (float) button.getHeight() * 0.75f);
    const auto tickWidth = fontSize * 1.1f;
    drawTickBox (g, button, 4.0f, ((float) button.getHeight() - tickWidth) * 0.5f, tickWidth, tickWidth,
                 button.getToggleState(), button.isEnabled(), over, down);
    g.setColour (button.findColour (juce::ToggleButton::textColourId).withMultipliedAlpha (button.isEnabled() ? 1.0f : 0.5f));
    g.setFont (uiFont (fontSize));
    drawFitted (g, button.getButtonText(),
                button.getLocalBounds().withTrimmedLeft (juce::roundToInt (tickWidth) + 10).withTrimmedRight (2),
                juce::Justification::centredLeft, 2);
}

void LoopMindLookAndFeel::drawLabel (juce::Graphics& g, juce::Label& label)
{
    g.fillAll (label.findColour (juce::Label::backgroundColourId));
    if (! label.isBeingEdited())
    {
        const auto alpha = label.isEnabled() ? 1.0f : 0.5f;
        const auto font = getLabelFont (label);
        g.setColour (label.findColour (juce::Label::textColourId).withMultipliedAlpha (alpha));
        g.setFont (font);
        const auto textArea = getLabelBorderSize (label).subtractedFrom (label.getLocalBounds());
        g.drawFittedText (label.getText(), textArea, label.getJustificationType(),
                          juce::jmax (1, (int) ((float) textArea.getHeight() / font.getHeight())),
                          juce::jmax (Type::minimumScale, label.getMinimumHorizontalScale()));
        g.setColour (label.findColour (juce::Label::outlineColourId).withMultipliedAlpha (alpha));
    }
    else if (label.isEnabled())
        g.setColour (label.findColour (juce::Label::outlineColourId));
    g.drawRect (label.getLocalBounds());
}

juce::Font LoopMindLookAndFeel::getTextButtonFont (juce::TextButton& button, int h)
{
    if (button.getComponentID() == "compact-control")
        return uiFont (juce::jlimit (Type::caption, Type::small, (float) h * 0.58f), true);
    return uiFont (juce::jlimit (Type::caption, Type::label, (float) h * 0.56f), true);
}

juce::Font LoopMindLookAndFeel::getComboBoxFont (juce::ComboBox& c)
{
    return uiFont (juce::jlimit (Type::caption, Type::label, (float) c.getHeight() * 0.58f));
}

juce::Font LoopMindLookAndFeel::getLabelFont (juce::Label& l)
{
    return l.getFont();
}

juce::Font LoopMindLookAndFeel::getPopupMenuFont()
{
    return uiFont (Type::label);
}
} // namespace lm
