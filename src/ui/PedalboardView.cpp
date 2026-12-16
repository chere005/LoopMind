#include "PedalboardView.h"
#include "FbvBoard.h"
#include "../midi/BoardKeys.h"
#include "LoopMindLookAndFeel.h"
#include "PerformanceLabels.h"
#include "TrackHeader.h"
#include "../model/PedalboardLayout.h"
#include "PedalboardPaint.h"

#include <algorithm>
#include <tuple>
#include <vector>

namespace lm
{
namespace
{
constexpr auto quiet = juce::dontSendNotification;
constexpr int kMaxKnobs = 4;

using namespace PedalboardPaint;

// Short cells in the Studio stack keep the badge and the action in separate rows.
juce::Rectangle<int> switchFace (juce::Rectangle<int> tile)
{
    return tile.getHeight() < 70 || tile.getWidth() < 100 ? tile.reduced (5, 3) : tile.reduced (9, 7);
}

juce::Rectangle<int> switchBadge (juce::Rectangle<int>& face)
{
    return face.removeFromTop (face.getHeight() < 40 ? 16 : juce::jlimit (18, 24, (face.getHeight() + 14) / 7));
}

// Tap actions have no controls below the name. Use the whole face, leaving a
// separate line for the hold when the Studio split has room for both.
void drawSwitchAction (juce::Graphics& g, juce::Rectangle<int> area, const juce::String& text,
                       juce::Colour colour, const juce::String& hold, bool marked)
{
    const auto h = (float) area.getHeight();
    const auto size = juce::jlimit (Type::body, 44.0f, h * 0.47f);
    const auto hint = juce::jlimit (Type::caption, 21.0f, h * 0.24f);
    const bool hasHold = hold.isNotEmpty() && area.getHeight() >= 30;
    const auto noteH = hasHold ? juce::roundToInt (hint + 4.0f) : 0;
    const auto actionH = juce::jmin (area.getHeight() - noteH, juce::roundToInt (size * 2.1f));
    area = area.withSizeKeepingCentre (area.getWidth(), actionH + noteH);
    g.setColour (colour);
    drawBigName (g, text, area.removeFromTop (actionH), size, juce::Justification::centred);
    if (hasHold)
        drawHoldLine (g, hold, area, marked, uiFont (hint, true), Palette::textDim);
}

/** A knob's name for a cell `width` px wide: the full name when it fits, else a short form. */
juce::String shortParamName (const juce::String& name, int width, const juce::Font& font, bool allowCut = true)
{
    const auto fitsIn = [&] (const juce::String& t) { return juce::GlyphArrangement::getStringWidth (font, t) <= (float) width - 2.0f; };
    if (fitsIn (name))
        return name;
    static const std::pair<const char*, const char*> shorts[] {
        { "Feedback", "Fdbk" }, { "Damping", "Damp" }, { "Resonance", "Reso" }, { "Position", "Pos" },
        { "Threshold", "Thresh" }, { "Attack", "Atk" }, { "Release", "Rel" }, { "Sensitivity", "Sens" },
        { "Smoothing", "Smooth" }, { "Cabinet", "Cab" }, { "Low cut", "Lo cut" }, { "High cut", "Hi cut" },
        { "Mid freq", "Mid Hz" }, { "Voicing", "Voice" }, { "Makeup", "Gain" }, { "Stages", "Stage" },
        { "Master", "Master" }, { "Treble", "Treb" }, { "Stereo", "Wide" }, { "Right cab", "Cab R" } };
    for (const auto& [full, abbreviation] : shorts)
        if (name == full)
        {
            if (fitsIn (abbreviation))
                return abbreviation;
            break;
        }
    if (! allowCut)
        return {};
    auto cut = name;   // no known short form that fits: drop letters (never an ellipsis, never squashed)
    while (cut.length() > 3 && ! fitsIn (cut))
        cut = cut.dropLastCharacters (1);
    return cut;
}

/** The header's mode title box. */
int titleWidth (const juce::String& text)
{
    return juce::GlyphArrangement::getStringWidthInt (uiFont (Type::title, true), text) + 24;
}

// Reserve the shortcut before fitting any label, including on a one-line tile.
juce::Rectangle<int> takeKeyCap (juce::Rectangle<int>& row)
{
    const int size = juce::jmin (18, row.getHeight());
    auto cap = row.removeFromRight (size);
    row.removeFromRight (row.getWidth() < 96 ? 2 : 4);
    return cap.withSizeKeepingCentre (size, size).reduced (1);
}

/** The computer key that plays a switch (src/midi/BoardKeys.h), as a small key cap. */
void drawKeyCap (juce::Graphics& g, juce::Rectangle<int> area, char key)
{
    if (key == 0 || area.isEmpty())
        return;
    const auto cap = area.toFloat();
    g.setColour (Palette::background.withAlpha (0.7f));
    g.fillRoundedRectangle (cap, 4.0f);
    g.setColour (Palette::line.brighter (0.3f));
    g.drawRoundedRectangle (cap, 4.0f, 1.0f);
    g.setColour (Palette::textDim);
    g.setFont (monoFont (juce::jmax (12.0f, cap.getHeight() * 0.68f)).boldened());
    g.drawText (juce::String::charToString ((juce::juce_wchar) (uint8_t) key), area, juce::Justification::centred, false);
}

/** The small line under a switch's sticker: its PEDALBOARD hold. */
juce::String holdNote (Action hold)
{
    switch (hold)
    {
        case Action::Count:      return {};
        case Action::NextPreset: return juce::String::fromUTF8 ("H: preset \xe2\x96\xb2");
        case Action::PrevPreset: return juce::String::fromUTF8 ("H: preset \xe2\x96\xbc");
        case Action::UndoLive:
        case Action::Undo:       return "H: undo";
        case Action::ShowTuner:  return "H: tuner";
        default:                 return "H: " + juce::String (actionName (hold));
    }
}
/** The order an effect's parameters take the stomp's few knobs: the Amp shows its Gain and
    input Gate (the noise gate) first, then Master, the voicing and the tone stack. */
std::vector<int> boardKnobOrder (FxType type, int numParameters)
{
    std::vector<int> order;
    if (type == FxType::Amp)
        order = { AmpParam::Gain, AmpParam::Gate, AmpParam::Master, AmpParam::Voicing,
                  AmpParam::Bass, AmpParam::Mid, AmpParam::Treble };
    else if (type == FxType::Whammy)
        order = { WhammyParam::Mode, WhammyParam::Mix, WhammyParam::Pedal, WhammyParam::Smoothing };
    for (int p = 0; p < numParameters; ++p)
        if (std::find (order.begin(), order.end(), p) == order.end())
            order.push_back (p);
    order.erase (std::remove_if (order.begin(), order.end(), [numParameters] (int p) { return p < 0 || p >= numParameters; }),
                 order.end());
    return order;
}

} // namespace

//==============================================================================
/** One stompbox: a footswitch (its name badge chooses what it does) or, compact, an effect
    in the rack (its badge puts it on a switch). Knobs = the chain slot's parameters
    (MixerPanel's specs); a pedal target shows the parameter the pedal moves. */
class PedalboardView::Stomp final : public juce::Component, public juce::SettableTooltipClient
{
public:
    Stomp (PedalboardView& view, BoardSlot boardSlot, int stompCode)
        : owner (view), slot (boardSlot), compact (boardSlot == BoardSlot::None)
    {
        badge.setTooltip (compact ? "Put this effect on a PEDALBOARD or LOOPER switch" : badgeTip());
        badge.onClick = [this]
        {
            if (compact)
                owner.showStompMenu (code, badge);
            else
                owner.showSwitchMenu (mode, slot, badge);
        };
        badge.setWantsKeyboardFocus (false);
        badge.setMouseClickGrabsKeyboardFocus (false);
        addAndMakeVisible (badge);
        for (int p = 0; p < kMaxKnobs; ++p)
        {
            auto& knob = knobs[(size_t) p];
            knob.setLookAndFeel (&owner.dialStyle);
            // Scrolling across a rack must never adjust the sound under the pointer.
            if (compact) knob.setScrollWheelEnabled (false);
            knob.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            knob.setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
            knob.setWantsKeyboardFocus (false);
            knob.setMouseClickGrabsKeyboardFocus (false);
            knob.onValueChange = [this, p]
            {
                const auto parameter = parameters[(size_t) p];
                if (parameter >= 0)
                    owner.controller.setStompParameter (effectCode(), parameter, (float) knobs[(size_t) p].getValue());
            };
            addChildComponent (knob);
            auto& choice = choices[(size_t) p];
            if (compact) choice.setScrollWheelEnabled (false);
            choice.setLookAndFeel (&owner.dialStyle);
            choice.setWantsKeyboardFocus (false);
            choice.setMouseClickGrabsKeyboardFocus (false);
            choice.onChange = [this, p]
            {
                const auto parameter = parameters[(size_t) p];
                const auto id = choices[(size_t) p].getSelectedId();
                if (parameter >= 0 && id > 0)
                    owner.controller.setStompParameter (effectCode(), parameter, (float) (id - 1));
            };
            addChildComponent (choice);
        }
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
        setCode (stompCode);
    }

    ~Stomp() override
    {
        for (auto& knob : knobs)
            knob.setLookAndFeel (nullptr);
        for (auto& choice : choices)
            choice.setLookAndFeel (nullptr);
    }

    bool controlsFit() const
    {
        if (keyChar != 0 && (keyBounds.isEmpty() || keyBounds.intersects (badge.getBounds()) || keyBounds.intersects (noteBounds)))
            return false;
        // The default Loops/Pedalboard split is only about 104 px per pedal.
        const bool splitPane = getWidth() >= 96 && getWidth() <= 140 && getHeight() >= 178;
        const bool smallSplit = getWidth() >= 74 && getWidth() < 96 && getHeight() >= 116;
        if (! compact && knobCount == 4 && (splitPane || smallSplit))
        {
            if (! labelsShown) return false;
            const auto bounds = labelBounds[0].getUnion (labelBounds[1]).getUnion (labelBounds[2]).getUnion (labelBounds[3]);
            for (const auto& label : labelBounds)
                if (label.getWidth() * 2 != bounds.getWidth() || label.getHeight() * 2 >= bounds.getHeight())
                    return false;
        }
        if (! compact && getHeight() >= 232 && getWidth() >= 128 && getWidth() <= 180 && knobCount == 4)
            for (int i = 0; i < knobCount; ++i)
            {
                const auto k = (size_t) i;
                const auto width = isChoice[k] ? choices[k].getWidth() : knobs[k].getWidth();
                if (width < 46 || ! labelsShown) return false;
            }
        juce::RectangleList<int> occupied;
        occupied.add (keyBounds);
        for (int i = 0; i < knobCount; ++i)
        {
            const auto index = (size_t) i;
            const juce::Component* control = isChoice[index] ? static_cast<const juce::Component*> (&choices[index]) : &knobs[index];
            if (! isChoice[index] && knobs[index].getTitle() != BoardStomps::name (effectCode()) + " / " + labels[index])
                return false;
            const auto bounds = control->getBounds();
            if (! control->isVisible() || bounds.getWidth() < 12 || bounds.getHeight() < 12
                || ! getLocalBounds().contains (bounds) || occupied.intersectsRectangle (bounds))
                return false;
            occupied.add (bounds);
            if (labelsShown)
            {
                if (shownLabels[index].isEmpty() || ! getLocalBounds().contains (labelBounds[index])
                    || occupied.intersectsRectangle (labelBounds[index]))
                    return false;
                occupied.add (labelBounds[index]);
            }
        }
        return true;
    }

    int getCode() const noexcept { return code; }
    BoardSlot getSlot() const noexcept { return slot; }

    /** The board mode whose assignment this switch shows (a LOOPER quick switch, or PEDALBOARD). */
    void setMode (BoardMode newMode)
    {
        if (mode == newMode)
            return;
        mode = newMode;
        badge.setTooltip (badgeTip());
        repaint();
    }

    /** A switch got another effect. */
    void setCode (int newCode)
    {
        if (newCode == code)
            return;
        code = newCode;
        parameters.fill (-1);   // the next show() sets the knobs up again
        knobCount = 0;
        for (auto& knob : knobs)
            knob.setColour (juce::Slider::rotarySliderFillColourId, stompColour (code));
        setTitle (BoardStomps::name (code));
    }

    /** The chain slot whose knobs show: a pedal target's effect (GAIN = Drive 1). */
    int effectCode() const noexcept
    {
        return BoardStomps::isPedal (code) ? BoardStomps::pedalEffect (BoardStomps::pedalAim (code)) : code;
    }

    /** `fx`: the chain slot's live settings (nullptr: no knobs). `noteText`: the line under the
        sticker (the hold); `marked`: it recalls the live track's preset (drawn on the presets' gold).
        `actionText`: a scene's state ("PLAYING"), under the note. */
    void show (const FxSlotConfig* fx, int stompState, const juce::String& stickerText, const juce::String& badgeLabel,
               const juce::String& noteText, bool marked = false, const juce::String& actionText = {},
               juce::Colour actionColour = {})
    {
        if (! compact)
            badge.setInterceptsMouseClicks (slot != BoardSlot::A || code != BoardStomps::kNone, false);
        state = stompState;
        sticker = stickerText;
        if (compact && BoardStomps::isPlugin (code) && getTooltip() != sticker)
        {
            setTooltip (sticker);
            setTitle (sticker);   // keep a long plug-in name available even on narrow cards
        }
        note = noteText;
        noteMarked = marked;
        action = actionText;
        actionTint = actionColour;
        if (! compact)   // the badge's tip names the hold too (the page's preset by name)
        {
            const auto tip = note.startsWith ("H: ") ? badgeTip() + ". H: " + note.fromFirstOccurrenceOf ("H: ", false, false).replace (PresetPage::marker(), {})
                                                         + (marked ? " (the live preset)" : juce::String())
                                                       : badgeTip();
            if (tip != badge.getTooltip())
                badge.setTooltip (tip);
        }
        badgeText = badgeLabel;
        badge.setButtonText (badgeLabel);
        resized();
        badge.setColour (juce::TextButton::buttonColourId, compact ? Palette::panelLight : stompColour (code).withAlpha (0.30f));
        // GAIN / DLY TIME show only what the pedal moves
        const auto aim = BoardStomps::isPedal (code) ? BoardStomps::pedalAim (code) : PedalAim::Count;
        const auto only = aim == PedalAim::Gain || aim == PedalAim::DelayTime ? BoardStomps::pedalParameter (aim) : -1;
        const auto maxKnobs = compact ? 3 : kMaxKnobs;
        int shown = 0;
        if (fx != nullptr)
        {
            const auto& info = fxTypeInfo (fx->type);
            const auto order = boardKnobOrder (fx->type, info.numParameters);
            for (size_t o = 0; o < order.size() && shown < maxKnobs; ++o)
            {
                const auto p = order[o];
                const auto& spec = info.parameters[(size_t) p];
                if (spec.hidden || (only >= 0 && p != only))
                    continue;
                const auto i = (size_t) shown++;
                const bool layoutChanged = parameters[i] != p || isChoice[i] != (spec.choices != nullptr);
                parameters[i] = p;
                isChoice[i] = spec.choices != nullptr;
                labels[i] = spec.name;
                if (isChoice[i])
                {
                    auto& choice = choices[i];
                    if (layoutChanged || choice.getNumItems() != spec.numChoices)
                    {
                        choice.clear (quiet);
                        for (int c = 0; c < spec.numChoices; ++c)
                            choice.addItem (spec.choices[c], c + 1);
                        choice.setTitle (spec.name);
                    }
                    if (! choice.isPopupActive())
                        choice.setSelectedId ((int) std::lround (fx->values[(size_t) p]) + 1, quiet);
                    choice.setTooltip (BoardStomps::name (effectCode()) + " / " + spec.name + "   " + choice.getText());
                }
                else
                {
                    auto& knob = knobs[i];
                    if (layoutChanged)
                    {
                        knob.setRange (spec.minimum, spec.maximum, spec.step);
                        knob.setDoubleClickReturnValue (true, spec.initial);
                        knob.setTitle (BoardStomps::name (effectCode()) + " / " + spec.name);
                        const juce::String unit (spec.unit);
                        knob.setTextValueSuffix (unit.isEmpty() || unit == "%" ? unit : " " + unit);
                        // A tile can be narrower than the text. Let the popup span its neighbours.
                        knob.setPopupDisplayEnabled (true, true, nullptr, -1);
                    }
                    if (! knob.isMouseButtonDown())
                        knob.setValue (fx->values[(size_t) p], quiet);
                }
            }
        }
        for (int i = shown; i < kMaxKnobs; ++i)
            parameters[(size_t) i] = -1;
        if (shown != knobCount)
        {
            knobCount = shown;
            resized();
        }
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        const auto colour = stompColour (code);
        const bool on = state == 1;
        const auto body = getLocalBounds().toFloat().reduced (2.0f);
        const auto corner = compact ? 7.0f : 10.0f;
        g.setColour (on ? colour.withAlpha (0.22f) : Palette::panelLight);
        g.fillRoundedRectangle (body, corner);
        g.setColour (on ? colour : Palette::line);
        g.drawRoundedRectangle (body, corner, on ? 2.5f : 1.2f);

        const auto led = ledBounds.toFloat();
        if (! led.isEmpty())   // a footswitch's LED (a rack effect shows on / off by its box)
        {
            g.setColour (on ? colour.brighter (0.4f) : Palette::background);
            g.fillEllipse (led);
            g.setColour (on ? colour : Palette::line.brighter (0.3f));
            g.drawEllipse (led, 1.2f);
            if (on)
            {
                g.setColour (colour.withAlpha (0.25f));
                g.fillEllipse (led.expanded (4.0f));
            }
        }

        drawKeyCap (g, keyBounds, keyChar);
        if (code == BoardStomps::kNone && action.isNotEmpty())
        {
            drawSwitchAction (g, getLocalBounds().reduced (7, 6).withTop (badge.getBottom() + 1),
                              action, Palette::text, note, noteMarked);
            return;
        }
        g.setColour (state < 0 ? Palette::textQuiet : (on ? Palette::text : Palette::textDim));
        const float nameSize = juce::jlimit (12.0f, compact ? 15.0f : 30.0f, (float) stickerBounds.getHeight() * 0.8f);
        if (singleRow)
        {
            if (inlineHold)
                drawHoldLine (g, holdText, noteBounds, false, uiFont (Type::minimumUi), noteMarked ? presetColour() : Palette::textDim);
        }
        else if (inlineHold)
        {
            g.setFont (fittedFont (sticker, nameSize, stickerBounds.getWidth(), true));
            drawFitted (g, sticker, stickerBounds, juce::Justification::centredRight, 1);
            drawHoldLine (g, holdText, noteBounds, noteMarked, uiFont (holdSize), Palette::textDim);
        }
        else
        {
            drawBigName (g, sticker, stickerBounds, nameSize,
                         compact ? juce::Justification::centredLeft : juce::Justification::centred);
            if (note.isNotEmpty() && ! noteBounds.isEmpty())
                drawHoldLine (g, note, noteBounds, noteMarked, uiFont (holdSize), Palette::textDim);
        }

        g.setColour (Palette::textQuiet);
        g.setFont (uiFont (knobLabelSize));
        if (labelsShown)
            for (int i = 0; i < knobCount; ++i)
                drawFitted (g, shownLabels[(size_t) i], labelBounds[(size_t) i], juce::Justification::centred, 1);
        if (BoardStomps::isScene (code))
        {
            // the scene's actual playback state (PLAYING, press to LAUNCH)
            if (action.isNotEmpty() && ! restBounds.isEmpty())
            {
                g.setFont (uiFont (Type::small, true));
                g.setColour (actionTint);
                drawFitted (g, action, restBounds.withHeight (juce::jmin (restBounds.getHeight(), 34)), juce::Justification::centred, 2);
            }
            return;
        }
        if (BoardStomps::isPreset (code) && ! compact && ! restBounds.isEmpty())
        {
            // a preset switch: playing / press to recall, or the empty slot and how to fill it
            g.setFont (uiFont (Type::small, true));
            g.setColour (on ? colour : Palette::textQuiet);
            const auto text = state < 0 ? juce::String ("empty: Save preset (above) adds the live sound")
                            : on ? juce::String ("PLAYING") : juce::String ("press to recall");
            drawFitted (g, text, restBounds, juce::Justification::centred, 2);
        }
        else if (! compact && state >= 0 && knobCount == 0 && ! restBounds.isEmpty())
        {
            g.setFont (uiFont (Type::small, true));
            g.setColour (on ? colour : Palette::textQuiet);
            const auto onText = BoardStomps::isPedal (code)
                                    ? juce::String::fromUTF8 ("PEDAL \xe2\x86\x90") : juce::String ("ON");
            drawFitted (g, on ? onText : juce::String ("OFF"), restBounds, juce::Justification::centred, 1);
        }
        if (state < 0 && BoardStomps::isPlugin (code) && ! compact)
            drawFitted (g, "empty insert", restBounds, juce::Justification::centred, 1);
    }

    void resized() override
    {
        const bool tight = getHeight() < 104;
        auto area = tight ? getLocalBounds().reduced (5, 3)
                          : compact ? getLocalBounds().reduced (5, 5) : switchFace (getLocalBounds());
        inlineHold = false;
        holdSize = Type::caption;
        singleRow = ! compact && knobCount > 0 && getHeight() < 54;
        keyBounds = {};
        if (compact)
        {
            // the name gets the room (on / off: the box's colour and border)
            auto top = area.removeFromTop (tight ? 16 : 20);
            top = top.withSizeKeepingCentre (top.getWidth(), juce::jmin (20, top.getHeight()));
            badge.setBounds (top.removeFromRight (20));
            ledBounds = {};
            top.removeFromRight (2);
            stickerBounds = top;
            noteBounds = {};
        }
        else if (singleRow)
        {
            // In the shortest Studio split the effect itself is the assignment button.
            // The hardware switch name and complete hold action remain in its tooltip.
            area = getLocalBounds().reduced (3, 2);
            auto line = area.removeFromTop (juce::jlimit (14, 18, getHeight() / 3));
            keyBounds = takeKeyCap (line);
            ledBounds = stickerBounds = noteBounds = {};
            inlineHold = note.startsWith ("H: ");
            if (inlineHold)
            {
                holdText = note.replace ("H: preset ", "H: ").replace (PresetPage::marker(), {});
                const auto w = juce::GlyphArrangement::getStringWidthInt (uiFont (Type::minimumUi), holdText) + 2;
                noteBounds = line.removeFromRight (juce::jmin (w, line.getWidth() / 2));
            }
            badge.setBounds (line);
            badge.setButtonText (sticker.replace ("DLY TIME", "DLY").replace ("CHORUS", "CHR").replace ("REVERB", "REV")
                                        .replace ("WHAMMY", "WHM").replace ("DELAY", "DLY"));
        }
        else
        {
            auto top = switchBadge (area);
            ledBounds = top.removeFromRight (top.getHeight()).reduced (2);
            top.removeFromRight (getWidth() < 100 ? 1 : 6);
            keyBounds = takeKeyCap (top);
            badge.setBounds (top.removeFromLeft (juce::jmin (top.getWidth(), 110)));
            const auto font = getLookAndFeel().getTextButtonFont (badge, badge.getHeight());
            badge.setButtonText (juce::GlyphArrangement::getStringWidth (font, badgeText) + 12.0f > (float) badge.getWidth()
                                     ? shortSlotLabel (badgeText) : badgeText);
            if (! tight)
                area.removeFromTop (2);
            stickerBounds = area.removeFromTop (tight ? 15 : juce::jlimit (18, 30, getHeight() / 6));
            noteBounds = {};
            inlineHold = note.startsWith ("H: ") && ! BoardStomps::isScene (code) && getHeight() < 158;
            if (inlineHold)
            {
                // Centre the pair. Keep the full hold description in the switch tooltip.
                const int width = stickerBounds.getWidth();
                const int gap = width < 135 ? 4 : 9;
                const int mark = noteMarked ? 14 : 0;
                const auto titleWidth = juce::GlyphArrangement::getStringWidthInt (uiFont (juce::jmax (12.0f, stickerBounds.getHeight() * 0.8f), true), sticker);
                holdText = note;
                holdSize = juce::jlimit (Type::minimumUi, 15.0f, stickerBounds.getHeight() * 0.65f);
                const auto holdWidth = [&] { return juce::GlyphArrangement::getStringWidthInt (uiFont (holdSize, noteMarked), holdText) + mark + 2; };
                const auto fits = [&] { return titleWidth + gap + holdWidth() <= width; };
                if (! fits())
                    holdText = holdText.replace ("H: preset ", "H: ");
                while (! fits() && holdSize > Type::minimumUi)
                    holdSize -= 1.0f;
                const int right = juce::jmin (holdWidth(), width * 55 / 100);
                auto pair = stickerBounds.withSizeKeepingCentre (juce::jmin (width, titleWidth + gap + right), stickerBounds.getHeight());
                noteBounds = pair.removeFromRight (right);
                stickerBounds = pair.withTrimmedRight (gap);
            }
            else if (note.isNotEmpty() && ! ((tight || (knobCount == 4 && getHeight() < 140)) && note == "pedal target"))
            {
                holdSize = getHeight() >= 158 ? Type::body : Type::caption;
                noteBounds = area.removeFromTop (getHeight() >= 158 ? 20 : 14);
            }
        }
        area.removeFromTop (tight ? 1 : 2);
        restBounds = area.getHeight() >= 14 ? area : juce::Rectangle<int>();
        layoutKnobs (area);
        for (size_t i = 0; i < (size_t) kMaxKnobs; ++i)
        {
            const bool used = (int) i < knobCount;
            knobs[i].setVisible (used && ! isChoice[i]);
            choices[i].setVisible (used && isChoice[i]);
        }
    }

    // Put selectors at the right so the dials and their captions get the full tile height.
    void layoutKnobs (juce::Rectangle<int> area)
    {
        labelsShown = false;
        knobLabelSize = Type::caption;
        if (knobCount <= 0 || area.isEmpty())
            return;
        constexpr int labelH = 15, choiceH = 22, minDial = 20, maxKnob = 74;
        const int minKnob = area.getHeight() < 41 ? 16 : 26;
        const auto font = uiFont (Type::caption);
        const int selectors = (int) std::count (isChoice.begin(), isChoice.begin() + knobCount, true);
        // In the side-by-side workspace four controls need two columns, including
        // the selector. Give both columns the space out to the edge of the badge.
        const bool narrowFour = ! compact && knobCount == 4 && area.getWidth() < 144;
        if (narrowFour && getWidth() >= 100 && ! singleRow)
            area = area.expanded (juce::jmax (0, (getWidth() - area.getWidth()) / 2 - 5), 0);
        const bool smallGrid = narrowFour && (area.getWidth() < 80 || area.getHeight() < 76);
        const int splitLabelH = smallGrid ? 12 : area.getWidth() < 104 ? 14 : labelH;
        const int splitSize = juce::jmin (maxKnob, area.getWidth() / 2 - 6, (area.getHeight() - 6) / 2 - splitLabelH);
        const int across = juce::jmin (maxKnob, area.getWidth() / knobCount - 4);
        const bool useGrid = narrowFour ? splitSize >= 18 : splitSize >= 34 && splitSize >= across + 6;
        if (! compact && knobCount >= 3 && useGrid)
        {
            labelsShown = true;
            knobLabelSize = smallGrid ? Type::caption : area.getWidth() < 104 ? Type::small : Type::body;
            int dial = 0, selector = knobCount - selectors;
            const auto rowH = splitSize + splitLabelH;
            const auto gap = juce::jmin (16, (area.getHeight() - 2 * rowH) / 3);
            const auto y = area.getCentreY() - rowH - gap / 2;
            for (int k = 0; k < knobCount; ++k)
            {
                const auto i = (size_t) k;
                const int position = isChoice[i] ? selector++ : dial++;
                const bool firstRow = position < knobCount - 2;
                const int columns = firstRow ? knobCount - 2 : 2;
                const int column = firstRow ? position : position - (knobCount - 2);
                const int w = area.getWidth() / columns;
                const juce::Rectangle<int> cell (area.getX() + column * w, firstRow ? y : y + rowH + gap, w, splitSize);
                if (isChoice[i])
                    choices[i].setBounds (cell.withSizeKeepingCentre (w - 2, juce::jmin (32, splitSize)));
                else
                    knobs[i].setBounds (cell.withSizeKeepingCentre (splitSize, splitSize));
                labelBounds[i] = { cell.getX(), cell.getBottom(), w, splitLabelH };
                shownLabels[i] = shortParamName (labels[i], w, uiFont (knobLabelSize));
            }
            return;
        }
        if (selectors > 0)
        {
            const int dials = knobCount - selectors;
            const int column = area.getWidth() / knobCount;
            const int reserve = juce::jmin (column, 34);
            const int selectorW = juce::jmin (compact ? 126 : 88, (area.getWidth() - dials * reserve) / selectors);
            auto selectorArea = area.removeFromRight (selectorW * selectors);
            const int dialW = area.getWidth() / juce::jmax (1, dials);
            labelsShown = area.getHeight() >= 32;
            const int caption = labelsShown ? labelH : 0;
            const int size = juce::jmin (maxKnob, area.getHeight() - caption, juce::jmax (12, dialW - 2));
            const int rowH = juce::jmax (size, juce::jmin (choiceH, area.getHeight() - caption));
            const int y = area.getY() + (area.getHeight() - rowH - caption) / 2;
            for (int k = 0; k < knobCount; ++k)
            {
                const auto i = (size_t) k;
                auto cell = isChoice[i] ? selectorArea.removeFromLeft (selectorW) : area.removeFromLeft (dialW);
                cell.setY (y);
                cell.setHeight (rowH);
                if (isChoice[i])
                    choices[i].setBounds (cell.withSizeKeepingCentre (juce::jmax (12, cell.getWidth() - 4), juce::jmin (choiceH, rowH)));
                else
                    knobs[i].setBounds (cell.withSizeKeepingCentre (size, size));
                labelBounds[i] = { cell.getX(), cell.getBottom(), cell.getWidth(), caption };
                shownLabels[i] = shortParamName (labels[i], cell.getWidth(), font);
            }
            return;
        }

        // All-dial effects can wrap to keep their names legible in tall narrow tiles.
        int cols = knobCount, size = 0;
        for (int pass = 0; pass < 3 && size == 0; ++pass)
        {
            for (int n = knobCount; n >= 1; --n)
            {
                const auto w = area.getWidth() / n;
                const auto rows = (knobCount + n - 1) / n;
                const int diameter = juce::jmin (maxKnob, w - 4, area.getHeight() / rows - (pass < 2 ? labelH : 0));
                if (diameter < (pass < 2 ? minKnob : minDial))
                    continue;
                if (pass == 0 && std::any_of (labels.begin(), labels.begin() + knobCount,
                                              [&] (const auto& name) { return shortParamName (name, w, font, false).isEmpty(); }))
                    continue;
                if (diameter > size)
                {
                    size = diameter;
                    cols = n;
                    labelsShown = pass < 2;
                }
                if (labelsShown) break;
            }
        }
        if (size == 0)
            size = juce::jmin (area.getHeight(), area.getWidth() / knobCount);
        const int rowH = size + (labelsShown ? labelH : 0);
        int y = area.getY() + (area.getHeight() - rowH * ((knobCount + cols - 1) / cols)) / 2;
        for (int start = 0; start < knobCount; start += cols, y += rowH)
        {
            const int w = area.getWidth() / juce::jmin (cols, knobCount - start);
            for (int k = 0; k < cols && start + k < knobCount; ++k)
            {
                const auto i = (size_t) (start + k);
                const auto cell = juce::Rectangle<int> (area.getX() + k * w, y, w, size);
                knobs[i].setBounds (cell.withSizeKeepingCentre (size, size));
                labelBounds[i] = { cell.getX(), cell.getBottom(), w, labelH };
                shownLabels[i] = shortParamName (labels[i], w, font);
            }
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        // All footswitches follow the same tap and hold path as hardware.
        if (usesFootswitch() && ! e.mods.isPopupMenu())
            owner.pressSlot (slot, true);
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        if (usesFootswitch())
        {
            owner.pressSlot (slot, false);
            return;
        }
        if (e.mouseWasClicked() && ! e.mods.isPopupMenu() && code != BoardStomps::kNone)
            owner.controller.toggleStomp (code);
    }

private:
    bool usesFootswitch() const noexcept
    {
        return ! compact && owner.onBoardSlot != nullptr;
    }

    juce::String badgeTip() const
    {
        return "Choose what " + slotLabel (slot) + " does in " + boardModeName (mode) + " mode";
    }

    PedalboardView& owner;
    const BoardSlot slot;
    const bool compact;
    const char keyChar = compact ? (char) 0 : BoardKeys::keyFor (slot);
    BoardMode mode = BoardMode::Pedalboard;
    int code = -2;   // set by the constructor's setCode
    int state = 0;
    juce::String sticker, note, badgeText, action;
    bool noteMarked = false;
    juce::Colour actionTint;
    juce::TextButton badge;
    struct EffectKnob final : juce::Slider
    {
        juce::String getTextFromValue (double value) override
        {
            return getTitle() + "   " + juce::Slider::getTextFromValue (value);
        }

        juce::String getTooltip() override
        {
            // Avoid layering a second tooltip over the live hover/drag readout.
            return getCurrentPopupDisplay() == nullptr ? getTextFromValue (getValue()) : juce::String();
        }
    };
    std::array<EffectKnob, kMaxKnobs> knobs;
    std::array<juce::ComboBox, kMaxKnobs> choices;
    std::array<int, kMaxKnobs> parameters { -1, -1, -1, -1 };
    std::array<bool, kMaxKnobs> isChoice {};
    std::array<juce::String, kMaxKnobs> labels, shownLabels;
    std::array<juce::Rectangle<int>, kMaxKnobs> labelBounds;
    juce::Rectangle<int> ledBounds, keyBounds, stickerBounds, noteBounds, restBounds;
    int knobCount = 0;
    bool labelsShown = false, inlineHold = false, singleRow = false;
    juce::String holdText;
    float holdSize = Type::caption, knobLabelSize = Type::caption;
};

//==============================================================================
// Keep the popup's full choice names. Only the closed selector uses compact text.
void PedalboardView::DialStyle::drawComboBox (juce::Graphics& g, int width, int height, bool down,
                                              int, int, int, int, juce::ComboBox& box)
{
    const auto bounds = box.getLocalBounds().toFloat().reduced (0.5f);
    g.setColour (down ? Palette::panel : Palette::background);
    g.fillRoundedRectangle (bounds, 4.0f);
    g.setColour (box.isMouseOver() ? Palette::accent : Palette::line);
    g.drawRoundedRectangle (bounds, 4.0f, 1.0f);
    const auto font = uiFont (Type::caption);
    auto value = box.getText();
    if (juce::GlyphArrangement::getStringWidth (font, value) > (float) width - 20.0f)
        value = value.replace (" stages", "").replace (" oct", "oct").replace ("Low-pass", "LP")
                     .replace ("Band", "BP").replace (" up", juce::String::fromUTF8 ("\xe2\x86\x91"))
                     .replace (" down", juce::String::fromUTF8 ("\xe2\x86\x93"));
    g.setColour (Palette::text);
    g.setFont (font);
    const bool small = width < 40;
    drawFitted (g, value, box.getLocalBounds().withTrimmedLeft (2).withTrimmedRight (small ? 10 : 14), juce::Justification::centred, 1);
    const float x = (float) width - (small ? 5.5f : 8.0f), y = (float) height * 0.5f;
    g.drawLine (x - 3, y - 1.5f, x, y + 1.5f, 1.5f);
    g.drawLine (x, y + 1.5f, x + 3, y - 1.5f, 1.5f);
}

// Leave the full sweep visible even at zero and on the smallest rack dials.
void PedalboardView::DialStyle::drawRotarySlider (juce::Graphics& g, int x, int y, int width, int height,
                                                 float position, float start, float end, juce::Slider& slider)
{
    const auto centre = juce::Rectangle<int> (x, y, width, height).toFloat().getCentre();
    const auto radius = juce::jmax (1.0f, 0.5f * (float) juce::jmin (width, height) - 2.0f);
    const auto angle = start + position * (end - start);
    const auto thickness = juce::jlimit (2.0f, 4.0f, radius * 0.24f);
    const auto arc = [&] (float to, juce::Colour colour)
    {
        juce::Path path;
        path.addCentredArc (centre.x, centre.y, radius, radius, 0.0f, start, to, true);
        g.setColour (colour);
        g.strokePath (path, juce::PathStrokeType (thickness, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    };
    arc (end, Palette::textQuiet.withAlpha (0.38f));
    arc (angle, slider.findColour (juce::Slider::rotarySliderFillColourId));
    g.setColour (Palette::text);
    g.drawLine ({ centre.getPointOnCircumference (radius * 0.28f, angle),
                  centre.getPointOnCircumference (radius * 0.76f, angle) }, 2.0f);
}

PedalboardView::PerformRack::PerformRack (PedalboardView& view, bool withFxMenu) : owner (view)
{
    addAndMakeVisible (cards);
    previous.setButtonText (juce::String::fromUTF8 ("\xe2\x97\x80"));
    next.setButtonText (juce::String::fromUTF8 ("\xe2\x96\xb6"));
    previous.setTooltip ("Previous rack page");
    next.setTooltip ("Next rack page");
    previous.onClick = [this] { turn (-1); };
    next.onClick = [this] { turn (1); };
    addFx.setTooltip ("Turn on an effect or edit Input FX");
    for (auto* button : { &previous, &next, &addFx })
    {
        button->setComponentID ("compact-control");
        button->setWantsKeyboardFocus (false);
        button->setMouseClickGrabsKeyboardFocus (false);
        button->setMouseCursor (juce::MouseCursor::PointingHandCursor);
        addChildComponent (button);
    }
    addFx.setVisible (withFxMenu);
    addFx.onClick = [this] { showEffects(); };
    for (int code = 0; code < (int) effects.size(); ++code)
    {
        if (code == TrackSlot::Wah) continue;   // its controls live under the expression pedal
        auto& card = effects[(size_t) code];
        card = std::make_unique<Stomp> (owner, BoardSlot::None, code);
        cards.addChildComponent (*card);
    }
}

void PedalboardView::PerformRack::turn (int step)
{
    const int target = juce::jlimit (0, pages - 1, page + step);
    if (target == page) return;
    owner.rackPage = target;
    resized();
}

void PedalboardView::PerformRack::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    if (pages == 1 || wheel.isInertial || e.mods.isAnyMouseButtonDown()) return;
    const auto delta = std::abs (wheel.deltaX) > std::abs (wheel.deltaY) ? wheel.deltaX : wheel.deltaY;
    const auto now = juce::Time::getMillisecondCounterHiRes();
    if (now - lastWheel > 250 || delta * distance < 0) distance = 0;
    lastWheel = now;
    distance += delta;
    if (std::abs (distance) >= (wheel.isSmooth ? 0.32f : 0.01f))
    {
        turn (distance < 0 ? 1 : -1);
        distance = 0;
    }
}

void PedalboardView::PerformRack::reveal (const juce::Component& effect)
{
    int index = 0;
    for (auto* card : cards.getChildren())
        if (card->isVisible())
        {
            if (card == &effect) { turn (index / columns - page); return; }
            ++index;
        }
}

void PedalboardView::PerformRack::resized()
{
    auto area = getLocalBounds();
    auto heading = area.removeFromLeft (PedalboardLayout::kRackHeadingWidth);
    addFx.setBounds (heading.withTrimmedTop (heading.getHeight() / 2).withHeight (juce::jmin (34, heading.getHeight() / 2)).reduced (6, 0));
    count = 0;
    for (auto* card : cards.getChildren())
        if (card->isVisible()) ++count;
    const bool paged = count > juce::jmax (1, area.getWidth() / 148);
    previous.setVisible (paged);
    next.setVisible (paged);
    if (paged)
    {
        previous.setBounds (area.removeFromLeft (38).reduced (2, 3));
        next.setBounds (area.removeFromRight (38).reduced (2, 3));
    }
    const int capacity = juce::jmax (1, area.getWidth() / 148);
    pages = juce::jmax (1, (count + capacity - 1) / capacity);
    columns = juce::jmax (1, (count + pages - 1) / pages);
    page = juce::jmin (owner.rackPage, pages - 1);
    previous.setEnabled (page > 0);
    next.setEnabled (page + 1 < pages);
    cards.setBounds (area);
    const int width = juce::jmin (area.getWidth(), columns * 260);
    int index = 0;
    for (auto* card : cards.getChildren())
        if (card->isVisible())
        {
            const int col = index % columns;
            const int left = col * width / columns;
            const int right = (col + 1) * width / columns;
            // Keep other pages outside the clipping parent without splitting any cards.
            const int x = index / columns == page ? left : left - width;
            card->setBounds (juce::Rectangle<int> (x, 0, right - left, area.getHeight()).reduced (2, 0));
            ++index;
        }
    repaint();
}

void PedalboardView::PerformRack::paint (juce::Graphics& g)
{
    auto heading = getLocalBounds().removeFromLeft (PedalboardLayout::kRackHeadingWidth);
    const bool menu = addFx.isVisible();
    if (menu) heading.setHeight (heading.getHeight() / 2);
    g.setColour (Palette::text);
    g.setFont (uiFont (Type::caption, true));
    auto title = juce::String ("RACK");
    if (pages > 1) title << "  " << page + 1 << "/" << pages;
    if (! menu) heading = heading.withSizeKeepingCentre (heading.getWidth(), 36);
    g.drawText (title, menu ? heading : heading.removeFromTop (18), juce::Justification::centred);
    g.setColour (Palette::textQuiet);
    g.setFont (uiFont (Type::caption));
    if (! menu) g.drawText ("No switch", heading, juce::Justification::centred);
    if (count == 0)
        g.drawText ("All effects on switches", cards.getBounds().reduced (12, 0),
                    juce::Justification::centredLeft);
}

void PedalboardView::PerformRack::showEffects()
{
    juce::PopupMenu menu;
    menu.addItem (100, "Edit Input FX...");
    menu.addSeparator();
    for (int code = 0; code < (int) effects.size(); ++code)
    {
        const auto state = owner.controller.stompState (code);
        if (state >= 0) menu.addItem (code + 1, owner.controller.stompName (code), true, state == 1);
    }
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (addFx),
                        [safe = juce::Component::SafePointer<PerformRack> (this)] (int id)
    {
        if (! safe || id == 0) return;
        if (id == 100)
        {
            if (safe->owner.onEditInputFx) safe->owner.onEditInputFx();
            return;
        }
        const int code = id - 1;
        if (safe->owner.controller.stompState (code) == 0) safe->owner.controller.toggleStomp (code);
        safe->refresh();
        if (auto& card = safe->effects[(size_t) code]; card && card->isVisible())
            safe->reveal (*card);
    });
}

PedalboardView::PerformRack::~PerformRack() = default;

void PedalboardView::PerformRack::refresh()
{
    refresh (toTrackChain (owner.controller.liveStack()).chain);
}

void PedalboardView::PerformRack::refresh (const FxStackConfig& chain)
{
    bool changed = page != owner.rackPage;
    for (auto& card : effects)
    {
        if (! card) continue;
        const auto code = card->getCode();
        const bool plugin = BoardStomps::isPlugin (code);
        const int state = plugin ? owner.controller.stompState (code) : (chain[(size_t) code].bypassed ? 0 : 1);
        // A bypassed effect keeps its place. Only empty insert slots and Pedalboard
        // switch assignments remove cards, regardless of the current board mode.
        const bool visible = state >= 0 && owner.inRack (code);
        if (card->isVisible() != visible)
        {
            card->setVisible (visible);
            changed = true;
        }
        if (visible)
            card->show (plugin ? nullptr : &chain[(size_t) code], state, owner.controller.stompName (code), "+", {});
    }
    if (changed) resized();
    owner.rackPage = page;
}

bool PedalboardView::PerformRack::controlsFit() const
{
    for (const auto& card : effects)
        if (card && card->isVisible())
        {
            const auto bounds = card->getBounds();
            if (BoardStomps::isPlugin (card->getCode()) && card->getTooltip() != owner.controller.stompName (card->getCode()))
                return false;
            if (! card->controlsFit() || (cards.getLocalBounds().intersects (bounds) && ! cards.getLocalBounds().contains (bounds)))
                return false;
        }
    return true;
}

std::vector<int> PedalboardView::PerformRack::codes (bool currentPageOnly) const
{
    std::vector<int> result;
    for (const auto* card : cards.getChildren())
        if (card->isVisible() && (! currentPageOnly || cards.getLocalBounds().contains (card->getBounds())))
            result.push_back (static_cast<const Stomp*> (card)->getCode());
    return result;
}

//==============================================================================
/** One LOOPER-mode switch (A-D, BANK, FUNCTION 1, TAP): what the switch does now, as the footer
    board describes it (describeBoardSwitch). Pressing it with the mouse presses the footswitch. */
class PedalboardView::LooperSwitch final : public juce::Component, public juce::SettableTooltipClient
{
public:
    LooperSwitch (PedalboardView& view, BoardSlot boardSlot)
        : owner (view), slot (boardSlot), keyChar (BoardKeys::keyFor (boardSlot))
    {
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
        setTitle (slotLabel (slot));
        setTooltip ("Press " + slotLabel (slot) + " as the footswitch does (key " + juce::String::charToString ((juce::juce_wchar) (uint8_t) keyChar) + ")");
    }

    void show (const BoardSwitchText& newText, juce::Colour newColour)
    {
        text = newText;
        colour = newColour;
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        const bool on = text.active;
        const bool lit = down || owner.engine.fbv().pressed (slot);
        const auto body = getLocalBounds().toFloat().reduced (2.0f);
        g.setColour (lit ? colour.withAlpha (0.38f) : (on ? colour.withAlpha (0.22f) : Palette::panelLight));
        g.fillRoundedRectangle (body, 10.0f);
        g.setColour (on || lit ? colour : Palette::line);
        g.drawRoundedRectangle (body, 10.0f, on || lit ? 2.5f : 1.2f);

        if (! ledBounds.isEmpty())
        {
            const auto led = ledBounds.toFloat();
            g.setColour (on ? colour.brighter (0.4f) : Palette::background);
            g.fillEllipse (led);
            g.setColour (on ? colour : Palette::line.brighter (0.3f));
            g.drawEllipse (led, 1.2f);
            if (on)
            {
                g.setColour (colour.withAlpha (0.25f));
                g.fillEllipse (led.expanded (4.0f));
            }
        }
        g.setColour (colour.withAlpha (0.30f));
        g.fillRoundedRectangle (badgeBounds.toFloat(), 4.0f);
        g.setColour (Palette::text);
        g.setFont (uiFont (Type::caption, true));
        const bool named = text.detail.isNotEmpty();
        const bool twoRows = named && meaningBounds.isEmpty() && slot >= BoardSlot::A && slot <= BoardSlot::D;
        const auto label = slotLabel (slot);
        drawFitted (g, juce::GlyphArrangement::getStringWidth (uiFont (Type::caption, true), label) + 6.0f > (float) badgeBounds.getWidth()
                           ? shortSlotLabel (label) : label,
                    badgeBounds, juce::Justification::centred, 1);
        drawKeyCap (g, keyBounds, keyChar);

        // a track / scene switch is named by its track; the others by what they do
        const auto action = text.meaning.contains ("press to ") ? text.meaning.fromLastOccurrenceOf ("press to ", false, false) : text.meaning;
        if (twoRows)
        {
            const auto line = badgeBounds.withX (badgeBounds.getRight() + 2).withRight (keyBounds.getX() - 2);
            g.setColour (colour);
            drawFitted (g, text.detail, line, juce::Justification::centredLeft, 1);
            g.setColour (text.colour);
            drawBigName (g, action, stickerBounds, Type::small, juce::Justification::centred);
            return;
        }
        g.setColour (named ? colour : text.colour);
        drawBigName (g, named ? text.detail : text.meaning, stickerBounds,
                     juce::jlimit (12.0f, 30.0f, (float) stickerBounds.getHeight() * 0.8f), juce::Justification::centred);
        if (named && ! meaningBounds.isEmpty())
        {
            g.setColour (text.colour);
            g.setFont (uiFont (Type::small, true));
            drawFitted (g, meaningBounds.getHeight() < 32 ? action : text.meaning, meaningBounds,
                        juce::Justification::centred, meaningBounds.getHeight() >= 32 ? 2 : 1);
        }
        if (text.hold.isNotEmpty() && ! holdBounds.isEmpty())
        {
            g.setColour (Palette::textQuiet);
            g.setFont (uiFont (Type::caption));
            drawFitted (g, text.hold, holdBounds, juce::Justification::centred, 1);
        }
    }

    void resized() override
    {
        auto area = switchFace (getLocalBounds());
        auto top = switchBadge (area);
        ledBounds = top.removeFromRight (top.getHeight()).reduced (2);
        top.removeFromRight (6);
        keyBounds = takeKeyCap (top);
        badgeBounds = top.removeFromLeft (juce::jmin (top.getWidth(), 110));
        if (area.getHeight() >= 20)
            area.removeFromTop (2);
        stickerBounds = area.removeFromTop (juce::jlimit (18, 34, getHeight() / 5));
        area.removeFromTop (2);
        holdBounds = area.getHeight() >= 30 ? area.removeFromBottom (16) : juce::Rectangle<int>();
        meaningBounds = area.getHeight() >= 14 ? area : juce::Rectangle<int>();
        if (meaningBounds.isEmpty() && slot >= BoardSlot::A && slot <= BoardSlot::D)
        {
            badgeBounds = badgeBounds.withWidth (16);
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu())
            return;
        down = true;
        owner.pressSlot (slot, true);
        repaint();
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        down = false;
        owner.pressSlot (slot, false);
        repaint();
    }

private:
    PedalboardView& owner;
    const BoardSlot slot;
    const char keyChar;
    BoardSwitchText text;
    juce::Colour colour = Palette::accent;
    bool down = false;
    juce::Rectangle<int> ledBounds, keyBounds, badgeBounds, stickerBounds, meaningBounds, holdBounds;
};

//==============================================================================
PedalboardView::PedalboardView (Engine& e, BoardController& c) : engine (e), controller (c)
{
    for (size_t i = 0; i < switches.size(); ++i)
    {
        const auto slot = BoardStomps::kPedalboardSlots[i];
        switches[i] = std::make_unique<Stomp> (*this, slot, engine.stompAssignment (BoardMode::Pedalboard, slot));
        addAndMakeVisible (*switches[i]);
        if (! (slot >= BoardSlot::Stomp && slot <= BoardSlot::Reverb))   // the quick switches stay stompboxes
        {
            looperCells[i] = std::make_unique<LooperSwitch> (*this, slot);
            addChildComponent (*looperCells[i]);
        }
    }
    addChildComponent (rackRow);
    wahCard = std::make_unique<Stomp> (*this, BoardSlot::None, TrackSlot::Wah);
    addAndMakeVisible (*wahCard);
    looperSwitches.setTooltip ("Assign scenes, effects or presets to STOMP, MODULATION, DELAY and REVERB in LOOPER mode");
    looperSwitches.onClick = [this] { showLooperSwitchesMenu(); };
    prevPage.setButtonText (juce::String::fromUTF8 ("\xe2\x97\x80"));
    nextPage.setButtonText (juce::String::fromUTF8 ("\xe2\x96\xb6"));
    prevPage.setTooltip ("Previous preset page for the STOMP-REVERB holds");
    nextPage.setTooltip ("Next preset page for the STOMP-REVERB holds");
    prevPage.onClick = [this] { controller.setPresetPage (controller.presetPage() - 1); refresh(); };
    nextPage.onClick = [this] { controller.setPresetPage (controller.presetPage() + 1); refresh(); };
    for (auto* button : { &prevPage, &nextPage })
    {
        button->setComponentID ("compact-control");
        button->setWantsKeyboardFocus (false);
        button->setMouseClickGrabsKeyboardFocus (false);
        addChildComponent (button);
    }
    tunerButton.setWantsKeyboardFocus (false);
    tunerButton.setMouseClickGrabsKeyboardFocus (false);
    tunerButton.onClick = [this] { if (onTuner) onTuner(); };
    addChildComponent (tunerButton);
    help.setComponentID ("compact-control");
    help.setTooltip ("How the pedalboard works");
    help.onClick = [this] { showHelp(); };
    savePreset.setTooltip ("Save the Input FX sound and what every switch does as a preset (it joins the FBV banks)");
    savePreset.onClick = [this] { savePresetDialog(); };
    saveDefault.setTooltip ("Make the Input FX sound and these switches the start of every new project");
    saveDefault.onClick = [this] { saveDefaultDialog(); };
    for (auto* button : std::initializer_list<juce::Button*> { &looperSwitches, &savePreset, &saveDefault, &help })
    {
        button->setWantsKeyboardFocus (false);
        button->setMouseClickGrabsKeyboardFocus (false);
        addAndMakeVisible (button);
    }
    setWantsKeyboardFocus (false);
    setOpaque (true);
    applyMode();
}

PedalboardView::~PedalboardView() = default;

juce::String PedalboardView::switchesFor (int code) const
{
    juce::StringArray names;
    for (const auto slot : BoardStomps::kPedalboardSlots)
        if (effectiveBoardEntry (engine.mapping(), slot).fxTarget == Target::action (Action::StompSwitch) && engine.stompAssignment (BoardMode::Pedalboard, slot) == code)
            names.add (slotLabel (slot));
    for (const auto slot : BoardStomps::kQuickSlots)
        if (engine.stompAssignment (BoardMode::Loop, slot) == code)
            names.add ("LOOPER " + slotLabel (slot));
    return names.joinIntoString (" + ");
}

bool PedalboardView::inRack (int code) const
{
    for (const auto slot : BoardStomps::kPedalboardSlots)
    {
        if (effectiveBoardEntry (engine.mapping(), slot).fxTarget != Target::action (Action::StompSwitch))
            continue;
        const auto assigned = engine.stompAssignment (BoardMode::Pedalboard, slot);
        if (assigned == code || (code == TrackSlot::Whammy && assigned == BoardStomps::pedalCode (PedalAim::Whammy)))
            return false;
    }
    return true;
}

void PedalboardView::assign (BoardMode mode, BoardSlot slot, int code)
{
    engine.setStompAssignment (mode, slot, code);
    if (onAssignmentsChanged)
        onAssignmentsChanged();
    refresh();
}

juce::PopupMenu PedalboardView::switchMenu (BoardMode mode, BoardSlot slot, int base) const
{
    const auto current = engine.stompAssignment (mode, slot);
    juce::PopupMenu menu;
    menu.addSectionHeader (slotLabel (slot) + " in " + boardModeName (mode) + " switches");
    if (mode == BoardMode::Loop)
    {
        for (int code = BoardStomps::kSceneBase; code < BoardStomps::kCount; ++code)
            menu.addItem (base + code + 1, BoardStomps::name (code), true, code == current);
        menu.addSeparator();
    }
    for (int code = 0; code < BoardStomps::kPluginBase; ++code)
        menu.addItem (base + code + 1, BoardStomps::name (code), true, code == current);
    menu.addSeparator();
    for (int code = BoardStomps::kPluginBase; code < BoardStomps::kPedalBase; ++code)
    {
        const auto state = controller.stompState (code);
        menu.addItem (base + code + 1, BoardStomps::name (code) + (state >= 0 ? ": " + controller.stompName (code) : juce::String (" (empty)")),
                      true, code == current);
    }
    menu.addSectionHeader ("Aim the pedal (its WAH position); press again: back to the wah");
    for (int code = BoardStomps::kPedalBase; code < BoardStomps::kPresetBase; ++code)
        menu.addItem (base + code + 1, BoardStomps::name (code), true, code == current);
    menu.addSectionHeader ("Recall a preset of the page");
    for (int code = BoardStomps::kPresetBase; code < BoardStomps::kSceneBase; ++code)
        menu.addItem (base + code + 1, BoardStomps::name (code) + ": " + controller.stompName (code), true, code == current);
    menu.addSeparator();
    menu.addItem (base + 1000, "Nothing", true, current == BoardStomps::kNone);
    return menu;
}

void PedalboardView::switchChosen (BoardMode mode, BoardSlot slot, int base, int result)
{
    result -= base;
    if (result == 1000)
        assign (mode, slot, BoardStomps::kNone);
    else if (result >= 1 && result <= BoardStomps::kCount)
        assign (mode, slot, result - 1);
}

void PedalboardView::showSwitchMenu (BoardMode mode, BoardSlot slot, juce::Component& target)
{
    const juce::Component::SafePointer<PedalboardView> safe (this);
    switchMenu (mode, slot, 0).showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&target), [safe, mode, slot] (int result)
    {
        if (safe != nullptr && result != 0)
            safe->switchChosen (mode, slot, 0, result);
    });
}

void PedalboardView::showLooperSwitchesMenu()
{
    // LOOPER's four quick switches, each a submenu with what it switches now
    constexpr int kStride = 2000;
    juce::PopupMenu menu;
    menu.addSectionHeader ("What STOMP, MODULATION, DELAY and REVERB do in LOOPER mode");
    for (size_t i = 0; i < BoardStomps::kQuickSlots.size(); ++i)
    {
        const auto slot = BoardStomps::kQuickSlots[i];
        const auto code = engine.stompAssignment (BoardMode::Loop, slot);
        menu.addSubMenu (slotLabel (slot) + ": " + (code == BoardStomps::kNone ? juce::String ("nothing") : controller.stompName (code)),
                         switchMenu (BoardMode::Loop, slot, (int) (i + 1) * kStride));
    }
    const juce::Component::SafePointer<PedalboardView> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&looperSwitches), [safe] (int result)
    {
        const auto index = result / kStride - 1;
        if (safe == nullptr || result == 0 || index < 0 || index >= (int) BoardStomps::kQuickSlots.size())
            return;
        safe->switchChosen (BoardMode::Loop, BoardStomps::kQuickSlots[(size_t) index], (index + 1) * kStride, result);
    });
}

void PedalboardView::showHelp()
{
    juce::AlertWindow::showAsync (juce::MessageBoxOptions()
                                      .withIconType (juce::MessageBoxIconType::InfoIcon)
                                      .withTitle ("The pedalboard")
                                      .withMessage (juce::String::fromUTF8 (
                                          "The Logic pedalboard on the FBV: the looper's one Input FX chain, before the looper. Loops are recorded with its sound.\n\n"
                                          "\xe2\x80\xa2 Click a switch to switch it, as its footswitch does. WHAMMY and DLY TIME select the WAH side of the pedal; "
                                          "again: back to the wah.\n"
                                          "\xe2\x80\xa2 Click a switch's name to choose what it does (an effect, a plugin insert, a pedal target or nothing).\n"
                                          "\xe2\x80\xa2 Effects on no switch sit in the rack below; their + puts them on a switch.\n"
                                          "\xe2\x80\xa2 Hold BANK \xe2\x96\xbc: previous preset. Hold A: undo.\n"
                                          "\xe2\x80\xa2 Tap A to record, close, mute or overdub the selected loop. Tap FUNCTION 2 or Tab: LOOPER.\n"
                                          "\xe2\x80\xa2 Hold STOMP, MODULATION, DELAY or REVERB (in both modes) for presets 1-4 of the current page; "
                                          "a tap then acts when you lift your foot.\n"
                                          "\xe2\x80\xa2 In LOOPER, STOMP, MODULATION, DELAY and REVERB select scenes 1-4. "
                                          "A-D control tracks. TAP stops / plays all; hold FUNCTION 2 or BANK \xe2\x96\xb2 to switch scenes at loop end or immediately; "
                                          "hold BANK \xe2\x96\xbc to redo the layer an undo took. "
                                          "The arrows below the board change the preset page.\n"
                                          "\xe2\x80\xa2 LOOPER switches (top right): what STOMP, MODULATION, DELAY and REVERB do in LOOPER mode."))
                                      .withButton ("OK")
                                      .withAssociatedComponent (this),
                                  nullptr);
}

void PedalboardView::showStompMenu (int code, juce::Component& target)
{
    juce::PopupMenu menu;
    menu.addSectionHeader ("Put " + controller.stompName (code) + " on a PEDALBOARD switch");
    for (size_t i = 0; i < BoardStomps::kPedalboardSlots.size(); ++i)
    {
        const auto slot = BoardStomps::kPedalboardSlots[i];
        if (effectiveBoardEntry (engine.mapping(), slot).fxTarget != Target::action (Action::StompSwitch))
            continue;
        const auto current = engine.stompAssignment (BoardMode::Pedalboard, slot);
        menu.addItem ((int) i + 1, slotLabel (slot) + (current != code && current != BoardStomps::kNone ? "   (now " + BoardStomps::sticker (current) + ")" : juce::String()),
                      true, current == code);
    }
    menu.addSectionHeader ("or on a LOOPER quick switch");
    for (size_t i = 0; i < BoardStomps::kQuickSlots.size(); ++i)
    {
        const auto slot = BoardStomps::kQuickSlots[i];
        const auto current = engine.stompAssignment (BoardMode::Loop, slot);
        menu.addItem (100 + (int) i, slotLabel (slot) + (current != code && current != BoardStomps::kNone ? "   (now " + BoardStomps::name (current) + ")" : juce::String()),
                      true, current == code);
    }
    const juce::Component::SafePointer<PedalboardView> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&target), [safe, code] (int result)
    {
        if (safe == nullptr || result == 0)
            return;
        const bool looper = result >= 100;
        const auto index = (size_t) (looper ? result - 100 : result - 1);
        const auto slot = looper ? BoardStomps::kQuickSlots[index] : BoardStomps::kPedalboardSlots[index];
        const auto mode = looper ? BoardMode::Loop : BoardMode::Pedalboard;
        // ticked: take it off that switch again
        safe->assign (mode, slot, safe->engine.stompAssignment (mode, slot) == code ? BoardStomps::kNone : code);
    });
}

void PedalboardView::visibilityChanged()
{
    if (isVisible())
    {
        refresh();
        startTimerHz (15);
    }
    else
    {
        stopTimer();
        pressSlot (heldSlot, false);   // a switch the mouse still holds is let go
    }
}

void PedalboardView::applyMode()
{
    if (heldSlot != BoardSlot::None)
        pressSlot (heldSlot, false);
    shownMode = engine.fbv().mode();
    const bool looper = shownMode == BoardMode::Loop;
    for (size_t i = 0; i < switches.size(); ++i)
    {
        const auto slot = switches[i]->getSlot();
        const bool quick = slot >= BoardSlot::Stomp && slot <= BoardSlot::Reverb;
        switches[i]->setMode (shownMode);
        switches[i]->setVisible (! looper || quick);
        if (looperCells[i] != nullptr)
            looperCells[i]->setVisible (looper);
    }
    prevPage.setVisible (looper);
    nextPage.setVisible (looper);
    rackRow.setVisible (! looper);
    resized();
    repaint();
}

void PedalboardView::pressSlot (BoardSlot slot, bool down)
{
    if (slot == BoardSlot::None)
        return;
    if (down)
    {
        if (heldSlot != BoardSlot::None)
            return;
        heldSlot = slot;
    }
    else
    {
        if (heldSlot != slot)
            return;
        heldSlot = BoardSlot::None;
    }
    if (onBoardSlot)
        onBoardSlot (slot, down);
}

void PedalboardView::report (const juce::String& message) const
{
    if (controller.onStatus)
        controller.onStatus (message);
}

void PedalboardView::savePresetDialog()
{
    auto* window = new juce::AlertWindow ("Save preset",
                                          "Saves the Input FX sound and what every switch does. The preset follows the factory presets in the FBV banks; "
                                          "recalling it puts the switches back.",
                                          juce::MessageBoxIconType::NoIcon);
    window->addTextEditor ("name", controller.suggestedPresetName());
    window->addButton ("Save", 1, juce::KeyPress (juce::KeyPress::returnKey));
    window->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    const juce::Component::SafePointer<PedalboardView> safe (this);
    window->enterModalState (true, juce::ModalCallbackFunction::create ([safe, window] (int result)
    {
        if (result == 1 && safe != nullptr)
            safe->savePresetNamed (window->getTextEditorContents ("name").trim(), false);
    }), true);
}

void PedalboardView::savePresetNamed (const juce::String& name, bool confirmed)
{
    if (name.isEmpty())
    {
        report ("Give the preset a name.");
        return;
    }
    if (! confirmed && controller.userPresetExists (name))
    {
        auto* window = new juce::AlertWindow ("Replace preset?", "A preset called \"" + name + "\" already exists.",
                                              juce::MessageBoxIconType::QuestionIcon);
        window->addButton ("Replace", 1, juce::KeyPress (juce::KeyPress::returnKey));
        window->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
        const juce::Component::SafePointer<PedalboardView> safe (this);
        window->enterModalState (true, juce::ModalCallbackFunction::create ([safe, name] (int result)
        {
            if (result == 1 && safe != nullptr)
                safe->savePresetNamed (name, true);
        }), true);
        return;
    }
    juce::String error;
    if (! controller.savePreset (name, error))
        report (error);
}

void PedalboardView::saveDefaultDialog()
{
    auto* window = new juce::AlertWindow ("Save as default",
                                          "New projects will start from this Input FX sound and these switch assignments. "
                                          "Restore factory default goes back to the factory Clean sound and the built-in switches.",
                                          juce::MessageBoxIconType::QuestionIcon);
    window->addButton ("Save as default", 1, juce::KeyPress (juce::KeyPress::returnKey));
    window->addButton ("Restore factory default", 2);
    window->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    const juce::Component::SafePointer<PedalboardView> safe (this);
    window->enterModalState (true, juce::ModalCallbackFunction::create ([safe] (int result)
    {
        if (safe == nullptr || result == 0)
            return;
        juce::String error;
        const bool ok = result == 1 ? safe->controller.saveAsDefault (error) : safe->controller.restoreFactoryDefault (error);
        if (! ok)
            safe->report (error);
    }), true);
}

void PedalboardView::timerCallback()
{
    refresh();
}

void PedalboardView::mouseUp (const juce::MouseEvent& e)
{
    if (! e.mouseWasClicked() || e.mods.isPopupMenu())
        return;
    if (function2Box.contains (e.getPosition()) && onToggleBoardMode)
    {
        onToggleBoardMode();
        return;
    }
    if (toeBounds().contains (e.getPosition()) && onBoardSlot)
    {
        const bool explicitSide = toeBounds().getHeight() > 22 && e.y >= pedalBox.getY() + 28;
        if (! explicitSide || (e.x >= pedalBox.getCentreX()) != pedal.wahPosition)
        {
            pressSlot (BoardSlot::ToeSwitch, true);
            pressSlot (BoardSlot::ToeSwitch, false);
        }
        return;
    }
    if (displayBox.contains (e.getPosition()) && onEditInputFx)
    {
        onEditInputFx();   // the display names the input chain: a click opens it in the mixer
        return;
    }
    if (shownMode == BoardMode::Loop)
        for (const auto& chip : presetChips)
            if (chip.bounds.contains (e.getPosition()))
            {
                controller.recallPresetAt (chip.index);
                refresh();
                return;
            }
}

void PedalboardView::mouseMove (const juce::MouseEvent& e)
{
    auto overChip = false;
    if (shownMode == BoardMode::Loop)
        for (const auto& chip : presetChips)
            overChip = overChip || chip.bounds.contains (e.getPosition());
    setMouseCursor (overChip || toeBounds().contains (e.getPosition()) || function2Box.contains (e.getPosition()) || displayBox.contains (e.getPosition())
                        ? juce::MouseCursor::PointingHandCursor
                                                                        : juce::MouseCursor::NormalCursor);
}

juce::Rectangle<int> PedalboardView::switchBounds (BoardSlot slot) const
{
    if (slot == BoardSlot::ToeSwitch) return toeBounds();
    if (slot == BoardSlot::Function2)
        return function2Box.reduced (2);
    for (const auto& box : switches)
        if (box->getSlot() == slot)
            return box->getBounds().reduced (2);
    return {};
}

bool PedalboardView::controlsFit() const
{
    const auto fits = [] (const auto& box) { return ! box->isVisible() || box->controlsFit(); };
    return std::all_of (switches.begin(), switches.end(), fits) && wahCard->controlsFit()
        && (! rackRow.isVisible() || rackRow.controlsFit());
}

void PedalboardView::refresh()
{
    if (engine.fbv().mode() != shownMode)
        applyMode();   // FUNCTION 2, Tab, `I` or a click switched the board: show its cells
    const auto mode = shownMode;
    const bool looper = mode == BoardMode::Loop;
    const auto chain = toTrackChain (controller.liveStack()).chain;   // the input chain, as it sounds now
    const auto fxFor = [&chain] (int code) -> const FxSlotConfig*
    {
        return BoardStomps::isChain (code) && code < (int) chain.size() ? &chain[(size_t) code] : nullptr;
    };

    for (auto& box : switches)
    {
        if (! box->isVisible())
            continue;   // a LOOPER cell shows this switch
        const auto slot = box->getSlot();
        const auto entry = effectiveBoardEntry (engine.mapping(), slot);
        const auto target = entry.targetFor (mode);
        // a preset hold names the page's preset; the one the live track plays is marked
        bool marked = false;
        const auto note = ! entry.supportsHold() && entry.valid ? juce::String()
                        : isPagePreset (entry.holdFor (mode)) ? pagePresetHold (&controller, entry.holdFor (mode), &marked)
                        : holdNote (entry.holdFor (mode));
        if (target.isContinuous() || target.getAction() != Action::StompSwitch)
        {
            // remapped in the MIDI panel to something that is no stompbox
            box->setCode (BoardStomps::kNone);
            const auto name = target == Target::action (Action::Cycle)
                                ? describeBoardSwitch (engine, &controller, slot).meaning.toUpperCase() : targetName (target);
            box->show (nullptr, -1, {}, slotLabel (slot), note, marked, name);
            continue;
        }
        const auto code = engine.stompAssignment (mode, slot);
        box->setCode (code);
        if (BoardStomps::isScene (code))
        {
            const auto text = describeBoardSwitch (engine, &controller, slot);
            // the hold (the page's preset by default), then what the tap does
            const auto sceneName = text.detail.isEmpty() ? BoardStomps::name (code) : text.detail;
            if (note.isEmpty())
                box->show (nullptr, controller.stompState (code), sceneName, slotLabel (slot), text.meaning);
            else
                box->show (nullptr, controller.stompState (code), sceneName, slotLabel (slot), note, marked, text.meaning, text.colour);
            continue;
        }
        auto sticker = code == BoardStomps::kNone ? juce::String ("-")
                     : BoardStomps::isPlugin (code) ? controller.stompName (code) : BoardStomps::sticker (code);
        auto noteText = BoardStomps::isPedal (code) && note.isEmpty() ? juce::String ("pedal target") : note;
        if (BoardStomps::isPreset (code))
        {
            // the preset by name; the note says which one of the list it is
            const auto index = controller.presetForSwitch (BoardStomps::presetSlot (code));
            sticker = index >= 0 ? controller.stompName (code) : juce::String ("NO PRESET");
            const auto page = "page " + juce::String (controller.presetPage() + 1);
            if (note.isEmpty())
                noteText = index >= 0 ? "preset " + juce::String (index + 1) + juce::String::fromUTF8 (" \xc2\xb7 ") + page
                                      : page + ": slot " + juce::String (BoardStomps::presetSlot (code) + 1) + " empty";
        }
        box->show (fxFor (box->effectCode()), code == BoardStomps::kNone ? -1 : controller.stompState (code), sticker,
                   slotLabel (slot), noteText, marked && noteText == note);
    }

    if (looper)
    {
        const auto& ts = engine.transport();
        const auto switchSet = engine.boardSwitches();
        const auto page = Engine::switchPage (switchSet, engine.boardTracks(), ts.numScenes.load());
        for (size_t i = 0; i < looperCells.size(); ++i)
            if (looperCells[i] != nullptr)
            {
                const auto slot = switches[i]->getSlot();
                // A-D wear the colour of the track they press (the page's tracks); scenes, BANK, TAP the accent
                const bool trackSwitch = slot >= BoardSlot::A && slot <= BoardSlot::D && ! switchSet.scenes;
                looperCells[i]->show (describeBoardSwitch (engine, &controller, slot),
                                      trackSwitch ? (engine.appMode() == AppMode::Song ? songTrackColour (controller.projectInfo(), 4 * page + ((int) slot - (int) BoardSlot::A))
                                                                          : Palette::track (4 * page + ((int) slot - (int) BoardSlot::A)))
                                    : Palette::accent);
            }
    }

    wahCard->show (fxFor (TrackSlot::Wah), controller.stompState (TrackSlot::Wah), BoardStomps::name (TrackSlot::Wah), "+", {});
    if (! looper)
        rackRow.refresh (chain);

    if (looper)
    {
        const auto shown = std::make_tuple (controller.presetList().size(), controller.presetSlots().current,
                                            controller.presetPage(), controller.presetPageCount());
        if (shown != std::make_tuple ((size_t) presetCount, livePreset, presetPage, presetPages))
        {
            presetCount = (int) std::get<0> (shown);
            livePreset = std::get<1> (shown);
            presetPage = std::get<2> (shown);
            presetPages = std::get<3> (shown);
            resized();   // the chips
            repaint (strip.getUnion (rackHeading));
        }
    }

    // the looper's one chain, on the board's input (docs/INPUT-FX.md)
    {
        const auto in = engine.boardInput();
        headline = "In " + juce::String (in.channel + 1) + (in.stereo ? "/" + juce::String (in.channel + 2) : juce::String());
    }
    sound = controller.soundName();
    // the display: the switch whose hold recalls the live preset, or the page it is on
    {
        const auto& slots = controller.presetSlots();
        soundIsPreset = slots.current >= 0;
        presetWhere = {};
        presetMarked = false;
        if (slots.selected >= 0)
        {
            for (const auto slot : BoardStomps::kPedalboardSlots)
            {
                const auto entry = effectiveBoardEntry (engine.mapping(), slot);
                if (entry.supportsHold() && isPagePreset (entry.holdFor (mode)) && pagePresetIndex (entry.holdFor (mode)) == slots.selected)
                {
                    presetWhere = slotLabel (slot);
                    presetMarked = true;
                    break;
                }
            }
            if (presetWhere.isEmpty())
                presetWhere = "preset " + juce::String (slots.current + 1);
        }
        else if (slots.currentElsewhere())
        {
            presetWhere = "on page " + juce::String (slots.currentPage() + 1);
        }
    }
    modeLine = boardModeText (engine);
    pedal = controller.pedalReadout();
    repaint (header);
    repaint (function2Box);
    repaint (displayBox);
    repaint (pedalBox);
}

void PedalboardView::paintFunction2 (juce::Graphics& g) const
{
    // FUNCTION 2 names the destination of a tap and any mapped hold.
    const bool looper = shownMode == BoardMode::Loop;
    const juce::String destination = looper ? "PEDALBOARD" : "LOOPER";
    const auto colour = looper ? Palette::accent : Palette::playing;
    const auto body = function2Box.toFloat().reduced (2.0f);
    g.setColour (Palette::panelLight);
    g.fillRoundedRectangle (body, 10.0f);
    g.setColour (colour.withAlpha (0.6f));
    g.drawRoundedRectangle (body, 10.0f, 1.5f);
    auto area = switchFace (function2Box);
    auto top = switchBadge (area);
    const bool pressed = engine.fbv().pressed (BoardSlot::Function2);
    if (pressed)
    {
        g.setColour (colour.withAlpha (0.25f));
        g.fillRoundedRectangle (body, 10.0f);
    }
    const auto key = BoardKeys::keyFor (BoardSlot::Function2);
    const auto keyBounds = takeKeyCap (top);
    drawKeyCap (g, keyBounds, key);
    const auto badge = top.removeFromLeft (juce::jmin (top.getWidth(), 110));
    g.setColour (Palette::background.withAlpha (0.6f));
    g.fillRoundedRectangle (badge.toFloat(), 4.0f);
    g.setColour (Palette::textDim);
    g.setFont (uiFont (Type::caption, true));
    const auto f2 = slotLabel (BoardSlot::Function2);
    drawFitted (g, juce::GlyphArrangement::getStringWidth (uiFont (Type::caption, true), f2) + 6.0f > (float) badge.getWidth() ? shortSlotLabel (f2) : f2, badge, juce::Justification::centred, 1);
    const auto text = describeBoardSwitch (engine, &controller, BoardSlot::Function2);
    drawSwitchAction (g, area, destination, colour, text.hold, text.presetMarked);
}

void PedalboardView::paintDisplay (juce::Graphics& g) const
{
    const auto body = displayBox.toFloat().reduced (2.0f);
    g.setColour (Palette::panelLight);
    g.fillRoundedRectangle (body, 10.0f);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (body, 10.0f, 1.2f);
    if (shownMode == BoardMode::Pedalboard)
    {
        auto area = displayBox.reduced (displayBox.getWidth() < 240 ? 8 : 15, 6);
        const bool tall = area.getHeight() >= 132 && area.getWidth() < area.getHeight() * 3;
        const auto align = tall ? juce::Justification::centred : juce::Justification::centredLeft;
        const auto caption = juce::jlimit (Type::caption, Type::label, area.getHeight() * 0.22f);
        const auto size = juce::jlimit (Type::label, 48.0f, area.getHeight() * 0.52f);
        const auto block = [&] (juce::Rectangle<int> box, const juce::String& label, const juce::String& value,
                                float height, juce::Colour labelColour, juce::Colour valueColour)
        {
            const int labelH = juce::jmin (box.getHeight() / 2, juce::roundToInt (caption + 4.0f));
            box = box.withSizeKeepingCentre (box.getWidth(), juce::jmin (box.getHeight(), labelH + juce::roundToInt (height * 1.2f)));
            g.setColour (labelColour);
            g.setFont (fittedFont (label, caption, box.getWidth(), true));
            drawFitted (g, label, box.removeFromTop (labelH), align);
            g.setColour (valueColour);
            g.setFont (fittedFont (value, height, box.getWidth(), true, Type::body));
            drawFitted (g, value, box, align);
        };
        if (presetWhere.isNotEmpty() && area.getWidth() >= 210 && area.getHeight() >= 38)
        {
            auto recall = tall ? area.removeFromBottom (area.getHeight() * 2 / 5)
                               : area.removeFromRight (area.getWidth() * 2 / 5);
            g.setColour (Palette::line.brighter (0.10f));
            if (tall)
                g.drawHorizontalLine (recall.getY(), (float) recall.getX() + 8, (float) recall.getRight() - 8);
            else
                g.drawVerticalLine (recall.getX(), (float) recall.getY() + 5, (float) recall.getBottom() - 5);
            recall.removeFromLeft (tall ? 0 : 12);
            area.removeFromRight (tall ? 0 : 10);
            block (recall, presetMarked ? "HOLD TO RECALL" : "LOCATION", presetWhere,
                   size * 0.68f, Palette::textDim, Palette::text);
        }
        block (area, "INPUT FX" + juce::String::fromUTF8 (" · ") + headline, sound,
               size, Palette::accent.brighter (0.25f), soundIsPreset ? presetColour() : Palette::text);
        return;
    }
    if (displayBox.getHeight() < 64)
    {
        auto info = displayBox.reduced (7, 3);
        g.setColour (Palette::accent);
        g.setFont (uiFont (Type::small, true));
        drawFitted (g, "INPUT FX: " + headline, info.removeFromTop (info.getHeight() / 2), juce::Justification::centredLeft);
        g.setColour (Palette::text);
        g.setFont (uiFont (Type::caption));
        drawFitted (g, modeLine, info, juce::Justification::centredLeft);
        return;
    }
    auto area = displayBox.reduced (12, 8);
    const auto line = juce::jmax (16, area.getHeight() / 3);
    g.setColour (Palette::accent);
    g.setFont (uiFont (juce::jlimit (14.0f, 26.0f, (float) line * 0.75f), true));
    drawFitted (g, "INPUT FX: " + headline, area.removeFromTop (line), juce::Justification::centredLeft, 1);
    // LOOPER: the mode and the page A-D press, then the sound
    {
        g.setColour (Palette::playing);
        g.setFont (uiFont (juce::jlimit (13.0f, 22.0f, (float) line * 0.65f), true));
        drawFitted (g, modeLine, area.removeFromTop (line), juce::Justification::centredLeft, 1);
    }
    // the preset (gold when the live sound is one of the list) and the switch whose hold recalls it
    const auto size = juce::jlimit (13.0f, 22.0f, (float) line * 0.65f);
    auto presetRow = area.removeFromTop (line);
    const auto whereColour = presetMarked ? presetColour() : Palette::textDim;
    if (presetWhere.isNotEmpty())
    {
        // LOOPER: no spare line, the switch sits at the right of the preset's
        const auto where = presetMarked ? "Hold " + presetWhere : presetWhere;
        const auto whereFont = uiFont (Type::small, true);
        const auto whereWidth = juce::jmin (presetRow.getWidth() / 2, juce::GlyphArrangement::getStringWidthInt (whereFont, where) + 8);
        g.setColour (whereColour);
        g.setFont (whereFont);
        drawFitted (g, where, presetRow.removeFromRight (whereWidth), juce::Justification::centredRight, 1);
    }
    g.setColour (soundIsPreset ? presetColour() : Palette::text);
    g.setFont (uiFont (size, soundIsPreset));
    drawFitted (g, "Preset: " + sound, presetRow, juce::Justification::centredLeft, 1);
}

juce::Rectangle<int> PedalboardView::toeBounds() const
{
    const bool small = pedalBox.getHeight() < 172 || pedalBox.getWidth() < 100;
    return pedalBox.reduced (small ? 6 : 10, small ? 6 : 8).removeFromTop (small ? 16 : 46);
}

void PedalboardView::paintPedal (juce::Graphics& g) const
{
    // the expression pedal: its position (toe switch: VOL / WAH) and what it plays
    const auto body = pedalBox.toFloat().reduced (2.0f);
    g.setColour (Palette::panelLight);
    g.fillRoundedRectangle (body, 12.0f);
    g.setColour (Palette::line.brighter (0.2f));
    g.drawRoundedRectangle (body, 12.0f, 1.2f);
    auto area = pedalBox.reduced (10, 8);

    const auto colour = pedal.target == "VOL" ? Palette::playing
                      : pedal.target == "WAH" ? Palette::overdubbing
                      : pedal.target == "WHAMMY" ? Palette::recording : Palette::selected;
    if (pedalBox.getHeight() < 172 || pedalBox.getWidth() < 100)
    {
        auto info = pedalBox.reduced (6, 6);
        g.setColour (Palette::textQuiet);
        g.setFont (uiFont (Type::caption));
        auto toe = info.removeFromTop (16);
        drawKeyCap (g, takeKeyCap (toe), BoardKeys::keyFor (BoardSlot::ToeSwitch));
        drawFitted (g, pedal.wahPosition ? juce::String ("Toe: ") + pedalAimLabel (pedal.aim) : juce::String ("Toe: VOL"), toe, juce::Justification::centred);
        auto value = info.removeFromBottom (17);
        drawKeyCap (g, value.removeFromLeft (16).withSizeKeepingCentre (16, 16).reduced (1), BoardKeys::kPedalDown);
        drawKeyCap (g, value.removeFromRight (16).withSizeKeepingCentre (16, 16).reduced (1), BoardKeys::kPedalUp);
        const auto meter = info.removeFromBottom (7).reduced (2, 1).toFloat();
        g.setColour (Palette::background);
        g.fillRoundedRectangle (meter, 2.0f);
        g.setColour (colour);
        g.fillRoundedRectangle (meter.withWidth (meter.getWidth() * juce::jlimit (0.0f, 1.0f, pedal.position)), 2.0f);
        g.setFont (uiFont (Type::small, true));
        drawFitted (g, pedal.target, info, juce::Justification::centred);
        g.setColour (Palette::text);
        drawFitted (g, pedal.value, value, juce::Justification::centred);
        return;
    }
    g.setColour (Palette::textQuiet);
    g.setFont (uiFont (Type::caption));
    auto toe = area.removeFromTop (16);
    drawKeyCap (g, takeKeyCap (toe), BoardKeys::keyFor (BoardSlot::ToeSwitch));
    drawFitted (g, juce::String::fromUTF8 ("TOE: VOL \xe2\x86\x94 ") + pedalAimLabel (pedal.aim), toe, juce::Justification::centred, 1);
    area.removeFromTop (4);

    // the two positions, the active one lit
    auto modes = area.removeFromTop (26);
    for (const auto wah : { false, true })
    {
        auto box = modes.removeFromLeft (modes.getWidth() / (wah ? 1 : 2)).reduced (2, 0);
        const bool lit = pedal.wahPosition == wah;
        g.setColour (lit ? (wah ? Palette::overdubbing : Palette::playing).withAlpha (0.25f) : Palette::background);
        g.fillRoundedRectangle (box.toFloat(), 5.0f);
        g.setColour (lit ? (wah ? Palette::overdubbing : Palette::playing) : Palette::textQuiet);
        g.setFont (uiFont (Type::body, true));
        drawFitted (g, wah ? pedalAimLabel (pedal.aim) : "VOL", box, juce::Justification::centred, 1);
    }
    area.removeFromTop (8);

    g.setColour (Palette::textDim);
    g.setFont (uiFont (Type::small));
    auto pedalLabel = area.removeFromTop (16);
    drawKeyCap (g, pedalLabel.removeFromLeft (16).reduced (1), BoardKeys::kPedalDown);
    drawKeyCap (g, pedalLabel.removeFromRight (16).reduced (1), BoardKeys::kPedalUp);
    drawFitted (g, "PEDAL", pedalLabel, juce::Justification::centred, 1);
    g.setColour (colour);
    g.setFont (uiFont (juce::jlimit (14.0f, 24.0f, (float) pedalBox.getWidth() / 7.0f), true));
    drawFitted (g, juce::String::fromUTF8 ("\xe2\x86\x92 ") + pedal.target, area.removeFromTop (28), juce::Justification::centred, 1);
    g.setColour (Palette::text);
    g.setFont (uiFont (Type::label));
    drawFitted (g, pedal.value, area.removeFromTop (24), juce::Justification::centred, 1);

    juce::String aimed;
    if (pedal.aim != PedalAim::Wah)
        aimed = juce::String ("aimed: ") + pedalAimLabel (pedal.aim);
    else
        aimed = "WAH position: wah";
    g.setColour (Palette::textQuiet);
    g.setFont (uiFont (Type::caption));
    drawFitted (g, aimed, area.removeFromBottom (16), juce::Justification::centred, 1);
    area.removeFromBottom (6);

    // the treadle: heel at the bottom, toe at the top
    auto treadle = area.withSizeKeepingCentre (juce::jmin (area.getWidth(), 56), area.getHeight()).toFloat();
    if (treadle.getHeight() > 20.0f)
    {
        g.setColour (Palette::background);
        g.fillRoundedRectangle (treadle, 8.0f);
        g.setColour (colour.withAlpha (0.5f));
        g.fillRoundedRectangle (treadle.withTop (treadle.getBottom() - treadle.getHeight() * juce::jlimit (0.0f, 1.0f, pedal.position)), 8.0f);
        g.setColour (Palette::line.brighter (0.3f));
        g.drawRoundedRectangle (treadle, 8.0f, 1.0f);
    }
}

void PedalboardView::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
    auto area = header;
    const bool looper = shownMode == BoardMode::Loop;
    const auto modeText = juce::String (looper ? "FBV Looper" : "FBV Pedals");
    const bool narrow = getWidth() < 680;
    const auto modeWidth = narrow ? 120 : titleWidth (modeText);
    auto modeBox = area.removeFromLeft (modeWidth);
    const auto modeColour = looper ? Palette::playing : Palette::accent;
    g.setColour (modeColour.withAlpha (0.18f));
    g.fillRoundedRectangle (modeBox.toFloat().reduced (0.0f, 3.0f), 6.0f);
    g.setColour (modeColour);
    g.setFont (uiFont (narrow ? Type::body : Type::title, true));
    drawFitted (g, modeText, modeBox, juce::Justification::centred, 1);
    area.removeFromLeft (14);
    g.setColour (Palette::textDim);
    g.setFont (uiFont (Type::body));
    if (area.getWidth() >= 140)
        drawFitted (g, looper ? "Click a switch to press it" : "Click a name to assign a switch",
                    area, juce::Justification::centredLeft, 1);

    paintFunction2 (g);
    paintDisplay (g);
    paintPedal (g);

    g.setColour (Palette::textQuiet);
    g.setFont (uiFont (Type::caption));
    if (looper)
        paintPresetStrip (g);
}

void PedalboardView::paintPresetStrip (juce::Graphics& g) const
{
    // the heading: what the list is and the page the four switches recall (the arrows under it)
    auto heading = rackHeading;
    g.setColour (Palette::textQuiet);
    g.setFont (uiFont (Type::caption, true));
    drawFitted (g, "PRESETS", heading.removeFromTop (16), juce::Justification::centredLeft, 1);
    g.setFont (uiFont (Type::caption));
    drawFitted (g, "page " + juce::String (presetPage + 1) + " / " + juce::String (presetPages), heading.removeFromTop (16),
                juce::Justification::centredLeft, 1);

    const auto gold = stompColour (BoardStomps::presetCode (0));
    const auto firstOnPage = presetPage * BoardStomps::kNumPresetSwitches;
    for (const auto& chip : presetChips)
    {
        const bool live = chip.index == livePreset;
        const bool onPage = chip.index >= firstOnPage && chip.index < firstOnPage + BoardStomps::kNumPresetSwitches;
        const auto body = chip.bounds.toFloat().reduced (2.0f);
        g.setColour (live ? gold.withAlpha (0.22f) : Palette::panelLight);
        g.fillRoundedRectangle (body, 7.0f);
        g.setColour (live ? gold : onPage ? gold.withAlpha (0.55f) : Palette::line);
        g.drawRoundedRectangle (body, 7.0f, live ? 2.5f : 1.2f);
        auto area = chip.bounds.reduced (8, 5);
        const auto& list = controller.presetList();
        const auto name = chip.index < (int) list.size() ? list[(size_t) chip.index].name : juce::String();
        g.setColour (live ? Palette::text : Palette::textDim);
        g.setFont (uiFont (Type::body, true));
        drawFitted (g, name, area.removeFromTop (juce::jmin (22, area.getHeight() / 2)), juce::Justification::centredLeft, 1);
        // the switch that recalls it (on the page), else where it is in the list
        juce::String switchName;
        if (onPage)
        {
            // HOLD STOMP / MODULATION / DELAY / REVERB (both modes), unless remapped
            const auto slot = (BoardSlot) ((int) BoardSlot::Stomp + chip.index - firstOnPage);
            const auto entry = effectiveBoardEntry (engine.mapping(), slot);
            if (entry.supportsHold() && entry.holdFor (shownMode) == defaultBoardHold (slot, shownMode))
                switchName = "H: " + slotLabel (slot);
        }
        juce::String where = "preset " + juce::String (chip.index + 1);
        if (switchName.isNotEmpty())
            where << juce::String::fromUTF8 (" \xc2\xb7 ") << switchName;
        if (live)
            where << juce::String::fromUTF8 (" \xc2\xb7 PLAYING");
        if (area.getWidth() < 132 && switchName.isNotEmpty())
            where = switchName;
        g.setColour (live ? gold : onPage ? Palette::textDim : Palette::textQuiet);
        g.setFont (uiFont (Type::caption));
        drawFitted (g, where, area.removeFromTop (16), juce::Justification::centredLeft, 1);
    }
    if (presetChips.empty())
    {
        g.setColour (Palette::textQuiet);
        g.setFont (uiFont (Type::small));
        drawFitted (g, "No presets: Save preset adds the live sound", strip, juce::Justification::centredLeft, 1);
    }
}

void PedalboardView::resized()
{
    // one layout for both modes (PedalboardLayout): the switch tiles never move or resize when the
    // board switches mode or the rack fills or empties
    const auto layout = PedalboardLayout::compute (getWidth(), getHeight());
    header = toRect (layout.header);
    tunerButton.setVisible (onTuner != nullptr);
    if (tunerButton.isVisible())
    {
        tunerButton.setBounds (header.removeFromRight (84).reduced (0, 2));
        header.removeFromRight (6);
    }
    help.setBounds (header.removeFromRight (34).reduced (0, 2));
    header.removeFromRight (6);

    // right to left: LOOPER switches, Save as default, Save preset; the title keeps its room and
    // the buttons take the short labels (then a narrower menu) when the pane is narrow
    auto& look = getLookAndFeel();
    const auto textWidth = [&look, this] (juce::TextButton& b, const juce::String& text)
    {
        return juce::GlyphArrangement::getStringWidthInt (look.getTextButtonFont (b, header.getHeight()), text) + 24;
    };
    const auto budget = header.getWidth() - titleWidth ("FBV Looper") - 12;
    constexpr int gap = 6;
    const auto fullLoop = juce::jmax (150, textWidth (looperSwitches, "LOOPER switches") + 22);
    auto loopWidth = fullLoop;
    auto presetText = juce::String ("Save preset"), defaultText = juce::String ("Save as default");
    const bool narrow = getWidth() < 680;
    looperSwitches.setButtonText (narrow ? "Switches" : "LOOPER switches");
    if (loopWidth + textWidth (savePreset, presetText) + textWidth (saveDefault, defaultText) + 2 * gap > budget)
        defaultText = "Save default";
    if (loopWidth + textWidth (savePreset, presetText) + textWidth (saveDefault, defaultText) + 2 * gap > budget)
        loopWidth = juce::jmax (110, budget - textWidth (savePreset, presetText) - textWidth (saveDefault, defaultText) - 2 * gap);
    if (narrow)
    {
        presetText = "Save";
        defaultText = "Default";
        loopWidth = 108;
    }
    savePreset.setButtonText (presetText);
    saveDefault.setButtonText (defaultText);
    looperSwitches.setBounds (header.removeFromRight (juce::jmin (loopWidth, header.getWidth())).reduced (0, 2));
    header.removeFromRight (gap);
    saveDefault.setBounds (header.removeFromRight (juce::jmin (textWidth (saveDefault, defaultText), header.getWidth())).reduced (0, 2));
    header.removeFromRight (gap);
    savePreset.setBounds (header.removeFromRight (juce::jmin (textWidth (savePreset, presetText), header.getWidth())).reduced (0, 2));
    header.removeFromRight (10);

    // the bottom strip, always reserved: PEDALBOARD's rack (effects on no switch), LOOPER's preset list
    rackHeading = toRect (layout.stripHeading);
    strip = toRect (layout.strip);
    rackRow.setBounds (rackHeading.getUnion (strip));

    // LOOPER: the page arrows under the heading, the presets as chips (the page's four always shown)
    auto arrows = rackHeading.withTrimmedTop (34).withHeight (juce::jmin (26, juce::jmax (0, rackHeading.getHeight() - 34)));
    prevPage.setBounds (arrows.removeFromLeft (40).reduced (0, 1));
    arrows.removeFromLeft (6);
    nextPage.setBounds (arrows.removeFromLeft (40).reduced (0, 1));
    presetChips.clear();
    if (shownMode == BoardMode::Loop && presetCount > 0)
    {
        const auto fits = juce::jmax (BoardStomps::kNumPresetSwitches, strip.getWidth() / 120);
        const auto shown = juce::jmin (presetCount, fits);
        const auto first = juce::jlimit (0, presetCount - shown, presetPage * BoardStomps::kNumPresetSwitches);
        auto row = strip;
        const auto width = PedalboardLayout::stripItemWidth (layout, shown);
        for (int i = 0; i < shown; ++i)
            presetChips.push_back ({ row.removeFromLeft (width).reduced (2, 0), first + i });
    }

    // the board: five columns of switches, the pedal at the right with the wah's own
    // controls right under its sweep
    wahCard->setBounds (toRect (layout.wah));
    pedalBox = toRect (layout.pedal);
    for (size_t i = 0; i < switches.size(); ++i)
    {
        switches[i]->setBounds (toRect (layout.cells[(size_t) switches[i]->getSlot()]));
        if (looperCells[i] != nullptr)
            looperCells[i]->setBounds (switches[i]->getBounds());
    }
    function2Box = toRect (layout.cells[(size_t) BoardSlot::Function2]);
    displayBox = toRect (layout.display);
}
} // namespace lm
