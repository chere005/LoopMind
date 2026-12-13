#pragma once

// Drawing the PEDALBOARD's tiles, shared by the app's view (PedalboardView) and the Pedalboard
// plugin's editor, so the switches look the same in both.

#include "LoopMindLookAndFeel.h"
#include "../model/PedalboardLayout.h"
#include "../midi/BoardStomps.h"

namespace lm
{
namespace PedalboardPaint
{
inline juce::String slotLabel (BoardSlot slot)
{
    return juce::String (juce::CharPointer_UTF8 (boardSlotInfo (slot).label));
}

/** The switch's name when its badge is narrow (a pane beside others). */
inline juce::String shortSlotLabel (const juce::String& label)
{
    if (label == "FUNCTION 1") return "FN 1";
    if (label == "FUNCTION 2") return "FN 2";
    if (label == "MODULATION") return "MOD";
    if (label == "STOMP")      return "STP";
    if (label == "DELAY")      return "DLY";
    if (label == "REVERB")     return "REV";
    return label;
}

/** The largest font up to `height` that fits `text` on one line in `width`. */
inline juce::Font fittedFont (const juce::String& text, float height, int width, bool strong, float minHeight = Type::minimumUi)
{
    auto font = uiFont (height, strong);
    const auto natural = juce::GlyphArrangement::getStringWidth (font, text);
    if (natural > (float) width && natural > 0.0f)
        font = uiFont (juce::jmax (minHeight, height * (float) width / natural), strong);
    return font;
}

/** A big name: one line if it fits at a readable size, else two lines (AUTO FUNK). */
inline void drawBigName (juce::Graphics& g, const juce::String& text, juce::Rectangle<int> area, float height,
                  juce::Justification just)
{
    const auto one = fittedFont (text, height, area.getWidth(), true);
    if (one.getHeight() >= height * 0.7f || ! text.containsChar (' '))
    {
        g.setFont (one);
        drawFitted (g, text, area, just, 1);
        return;
    }
    const auto first = text.upToFirstOccurrenceOf (" ", false, false);
    const auto rest = text.fromFirstOccurrenceOf (" ", false, false);
    const auto longer = first.length() >= rest.length() ? first : rest;
    const auto lineHeight = juce::jmin ((float) area.getHeight() * 0.5f, height);
    g.setFont (fittedFont (longer, lineHeight, area.getWidth(), true));
    drawFitted (g, first + "\n" + rest, area, just, 2);
}

/** The gold of the preset switches (one for the four): the LOOPER presets strip, and the hold line
    of the switch whose preset is the current one. */
inline juce::Colour presetColour() { return juce::Colour (0xfff6c560); }

/** A switch's hold line ("hold: undo"), centred in `area`. `marked`: the hold recalls the current
    preset ("hold: ▶ Clean", PresetPage::holdText): bold on a gold pill, so it reads apart from an
    effect's LED and outline and from a scene's PLAYING. */
inline void drawHoldLine (juce::Graphics& g, const juce::String& text, juce::Rectangle<int> area, bool marked,
                          const juce::Font& font, juce::Colour normal)
{
    if (text.isEmpty() || area.isEmpty())
        return;
    if (! marked)
    {
        g.setColour (normal);
        g.setFont (font);
        drawFitted (g, text, area, juce::Justification::centred, 1);
        return;
    }
    const auto bold = font.boldened();
    const auto width = juce::jmin ((float) area.getWidth(), juce::GlyphArrangement::getStringWidth (bold, text) + 14.0f);
    // never shorter than the text: a short footer band grows the pill a little around its centre
    const auto pill = area.toFloat().withSizeKeepingCentre (width, juce::jmax ((float) area.getHeight(), bold.getHeight() + 3.0f));
    g.setColour (presetColour().withAlpha (0.20f));
    g.fillRoundedRectangle (pill, pill.getHeight() * 0.5f);
    g.setColour (presetColour());
    g.drawRoundedRectangle (pill.reduced (0.5f), pill.getHeight() * 0.5f, 1.0f);
    g.setFont (bold);
    drawFitted (g, text, pill.toNearestInt().reduced (5, 0), juce::Justification::centred, 1);
}

/** A stompbox colour per effect family (drives warm, modulation cool, ambience violet); a
    pedal target takes the colour of the effect it plays. */
inline juce::Colour stompColour (int code)
{
    if (BoardStomps::isScene (code))
        return Palette::accent;
    if (BoardStomps::isPreset (code))
        return presetColour();   // presets: one gold for the four
    if (BoardStomps::isPedal (code))
        code = BoardStomps::pedalEffect (BoardStomps::pedalAim (code));
    if (BoardStomps::isPlugin (code))
        return juce::Colour (0xff9aa3b5);
    if (! BoardStomps::isChain (code))
        return Palette::textQuiet;
    switch (BoardStomps::chainType (code))
    {
        case FxType::Whammy:     return juce::Colour (0xffff6b9a);
        case FxType::Wah:        return juce::Colour (0xffffb547);
        case FxType::AutoFunk:   return juce::Colour (0xffffd54a);
        case FxType::Compressor: return juce::Colour (0xff4fc3f7);
        case FxType::Drive:      return BoardStomps::chainInstance (code) == 0 ? juce::Colour (0xff3ddc97) : juce::Colour (0xffff8a50);
        case FxType::Amp:        return juce::Colour (0xffd9b38c);
        case FxType::Cab:        return juce::Colour (0xffb08d6a);
        case FxType::Eq:         return juce::Colour (0xffc0c6d4);
        case FxType::Phaser:     return juce::Colour (0xffb388ff);
        case FxType::Chorus:     return juce::Colour (0xff5b8cff);
        case FxType::Tremolo:    return juce::Colour (0xff26c6da);
        case FxType::Delay:      return juce::Colour (0xff7ee081);
        case FxType::Room:       return juce::Colour (0xff9575cd);
        case FxType::Reverb:     return juce::Colour (0xffce93d8);
        default:                 return Palette::accent;
    }
}

inline juce::Rectangle<int> toRect (const PedalboardLayout::Box& box)
{
    return { box.x, box.y, box.w, box.h };
}

} // namespace PedalboardPaint
} // namespace lm
