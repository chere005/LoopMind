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
    g.setFont (monoFont (cap.getHeight() * 0.62f));
    g.drawText (juce::String::charToString ((juce::juce_wchar) (uint8_t) key), area, juce::Justification::centred, false);
}

/** The small line under a switch's sticker: its PEDALBOARD hold. */
juce::String holdNote (Action hold)
{
    switch (hold)
    {
        case Action::Count:      return {};
        case Action::NextPreset: return juce::String::fromUTF8 ("hold: preset \xe2\x96\xb2");
        case Action::PrevPreset: return juce::String::fromUTF8 ("hold: preset \xe2\x96\xbc");
        case Action::UndoLive:
        case Action::Undo:       return "hold: undo";
        case Action::ShowTuner:  return "hold: tuner";
        default:                 return "hold: " + juce::String (actionName (hold));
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
class PedalboardView::Stomp final : public juce::Component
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
        state = stompState;
        sticker = stickerText;
        note = noteText;
        noteMarked = marked;
        action = actionText;
        actionTint = actionColour;
        if (! compact)   // the badge's tip names the hold too (the page's preset by name)
        {
            const auto tip = note.startsWith ("hold: ") ? badgeTip() + ". Hold: " + note.fromFirstOccurrenceOf ("hold: ", false, false).replace (PresetPage::marker(), {})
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
                }
                else
                {
                    auto& knob = knobs[i];
                    if (layoutChanged)
                    {
                        knob.setRange (spec.minimum, spec.maximum, spec.step);
                        knob.setDoubleClickReturnValue (true, spec.initial);
                        knob.setTitle (spec.name);
                        knob.setTooltip (spec.name);   // the name, where the box has no room to print it
                        const juce::String unit (spec.unit);
                        knob.setTextValueSuffix (unit.isEmpty() || unit == "%" ? unit : " " + unit);
                        knob.setPopupDisplayEnabled (true, true, this);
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
        g.setColour (state < 0 ? Palette::textQuiet : (on ? Palette::text : Palette::textDim));
        drawBigName (g, sticker, stickerBounds, juce::jlimit (12.0f, compact ? 15.0f : 30.0f, (float) stickerBounds.getHeight() * 0.8f),
                     compact ? juce::Justification::centredLeft : juce::Justification::centred);
        if (note.isNotEmpty() && ! noteBounds.isEmpty())
        {
            // no room under it for a scene's state: the note carries it too
            const auto line = action.isNotEmpty() && restBounds.isEmpty() ? action + juce::String::fromUTF8 (" \xc2\xb7 ") + note : note;
            drawHoldLine (g, line, noteBounds, noteMarked, uiFont (Type::caption), Palette::textQuiet);
        }

        g.setColour (Palette::textQuiet);
        g.setFont (uiFont (Type::caption));
        if (knobsShown && labelsShown)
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
        else if (! compact && state >= 0 && ! knobsShown && ! restBounds.isEmpty())
        {
            g.setFont (uiFont (Type::small, true));
            g.setColour (on ? colour : Palette::textQuiet);
            const auto onText = BoardStomps::isPedal (code) && BoardStomps::pedalAim (code) != PedalAim::Whammy
                                    ? juce::String::fromUTF8 ("PEDAL \xe2\x86\x90") : juce::String ("ON");
            drawFitted (g, on ? onText : juce::String ("OFF"), restBounds, juce::Justification::centred, 1);
        }
        if (state < 0 && BoardStomps::isPlugin (code) && ! compact)
            drawFitted (g, "empty insert", restBounds, juce::Justification::centred, 1);
    }

    void resized() override
    {
        auto area = compact ? getLocalBounds().reduced (5, 5) : switchFace (getLocalBounds());
        keyBounds = {};
        if (compact)
        {
            // the name gets the room (on / off: the box's colour and border)
            auto top = area.removeFromTop (area.getHeight() < 50 ? area.getHeight() : 20);
            top = top.withSizeKeepingCentre (top.getWidth(), juce::jmin (20, top.getHeight()));
            badge.setBounds (top.removeFromRight (20));
            ledBounds = {};
            top.removeFromRight (2);
            stickerBounds = top;
            noteBounds = {};
        }
        else
        {
            auto top = switchBadge (area);
            ledBounds = top.removeFromRight (top.getHeight()).reduced (2);
            top.removeFromRight (getWidth() < 100 ? 1 : 6);
            if (keyChar != 0 && top.getWidth() >= 96)   // the key cap, when the name keeps its room
            {
                keyBounds = top.removeFromRight (top.getHeight()).reduced (1);
                top.removeFromRight (4);
            }
            badge.setBounds (top.removeFromLeft (juce::jmin (top.getWidth(), 110)));
            const auto badgeFont = getLookAndFeel().getTextButtonFont (badge, badge.getHeight());
            badge.setButtonText (juce::GlyphArrangement::getStringWidth (badgeFont, badgeText) + 8.0f > (float) badge.getWidth()
                                     ? shortSlotLabel (badgeText) : badgeText);
            if (area.getHeight() >= 20)
                area.removeFromTop (2);
            stickerBounds = area.removeFromTop (juce::jlimit (18, 34, getHeight() / 5));
            noteBounds = (note.isNotEmpty() && area.getHeight() >= 14) || area.getHeight() > 60
                             ? area.removeFromTop (14) : juce::Rectangle<int>();
        }
        area.removeFromTop (2);
        restBounds = area.getHeight() >= 14 ? area : juce::Rectangle<int>();
        layoutKnobs (area);
        for (size_t i = 0; i < (size_t) kMaxKnobs; ++i)
        {
            const bool used = knobsShown && (int) i < knobCount;
            knobs[i].setVisible (used && ! isChoice[i]);
            choices[i].setVisible (used && isChoice[i]);
        }
    }

    /** The knobs and choice boxes in `area`, each with its name under it at the caption size: as many knobs per
        row as their names fit beside each other (a long name gives way to its short form), a choice box on a row
        of its own. Where even that leaves the dials too small, they show without names (the title says what
        they are); where there is no room for a dial the switch shows ON / OFF. */
    void layoutKnobs (juce::Rectangle<int> area)
    {
        knobsShown = false;
        labelsShown = false;
        if (knobCount <= 0 || area.getHeight() < 30)
            return;
        constexpr int labelH = 15, choiceH = 22, minKnob = 26, minDial = 20, maxKnob = 64;
        const auto font = uiFont (Type::caption);
        struct Row { int first, count; bool choice; };
        std::vector<Row> rows;
        const auto build = [&] (int cols)
        {
            rows.clear();
            for (int i = 0; i < knobCount;)
            {
                if (isChoice[(size_t) i]) { rows.push_back ({ i, 1, true }); ++i; continue; }
                int n = 0;
                while (i + n < knobCount && n < cols && ! isChoice[(size_t) (i + n)]) ++n;
                rows.push_back ({ i, n, false });
                i += n;
            }
        };
        const auto neededHeight = [&] (int knobSize)
        {
            int h = 0;
            for (const auto& r : rows)
                h += (r.choice ? choiceH : knobSize) + labelH;
            return h;
        };
        const auto widthOfRow = [&] (const Row& r) { return area.getWidth() / juce::jmax (1, r.count); };
        const auto namesFit = [&] (bool allowCut)   // every name whole or in its short form (allowCut: or cut short)
        {
            for (const auto& r : rows)
                for (int k = 0; k < r.count; ++k)
                    if (shortParamName (labels[(size_t) (r.first + k)], widthOfRow (r), font, allowCut).isEmpty())
                        return false;
            return true;
        };
        bool named = true;
        int chosenKnob = 0, chosenCols = 0;
        for (int pass = 0; pass < 3 && chosenKnob == 0; ++pass)   // 0: names (short forms), 1: names cut short, 2: dials only
        {
            named = pass < 2;
            for (int cols = juce::jmax (1, knobCount); cols >= 1; --cols)
            {
                build (cols);
                if (named && ! namesFit (pass == 1))
                    continue;
                int knob = maxKnob;
                for (const auto& r : rows)
                    if (! r.choice)
                        knob = juce::jmin (knob, widthOfRow (r) - 4);
                const auto labelsHeight = named ? 0 : (int) rows.size() * labelH;
                for (; knob >= (named ? minKnob : minDial) && neededHeight (knob) - labelsHeight > area.getHeight(); --knob) {}
                if (knob >= (named ? minKnob : minDial) && (named || knob > chosenKnob))
                {
                    chosenKnob = knob;
                    chosenCols = cols;
                    if (named)
                        break;   // the widest layout whose names fit
                }
            }
        }
        if (chosenKnob > 0)
            build (chosenCols);   // dials only: the layout with the biggest dials
        if (chosenKnob == 0)
            return;
        knobsShown = true;
        labelsShown = named;
        const auto used = neededHeight (chosenKnob) - (named ? 0 : (int) rows.size() * labelH);
        auto y = area.getY() + juce::jmax (0, (area.getHeight() - used) / 2);
        for (const auto& r : rows)
        {
            const auto w = widthOfRow (r);
            for (int k = 0; k < r.count; ++k)
            {
                const auto i = (size_t) (r.first + k);
                const auto cell = juce::Rectangle<int> (area.getX() + k * w, y, w, (r.choice ? choiceH : chosenKnob)).reduced (2, 0);
                if (r.choice)
                    choices[i].setBounds (cell);
                else
                    knobs[i].setBounds (cell.withSizeKeepingCentre (chosenKnob, chosenKnob));
                shownLabels[i] = named ? shortParamName (labels[i], w, font) : juce::String();
                labelBounds[i] = { area.getX() + k * w, y + cell.getHeight(), w, labelH };
            }
            y += (r.choice ? choiceH : chosenKnob) + (named ? labelH : 0);
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        // A-D need both edges in PEDALBOARD too, so a hold never toggles the effect.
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
        return ! compact && (mode == BoardMode::Loop || (slot >= BoardSlot::A && slot <= BoardSlot::D));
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
    std::array<juce::Slider, kMaxKnobs> knobs;
    std::array<juce::ComboBox, kMaxKnobs> choices;
    std::array<int, kMaxKnobs> parameters { -1, -1, -1, -1 };
    std::array<bool, kMaxKnobs> isChoice {};
    std::array<juce::String, kMaxKnobs> labels, shownLabels;
    std::array<juce::Rectangle<int>, kMaxKnobs> labelBounds;
    juce::Rectangle<int> ledBounds, keyBounds, stickerBounds, noteBounds, restBounds;
    int knobCount = 0;
    bool knobsShown = false, labelsShown = false;
};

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
            const auto line = badgeBounds.withX (badgeBounds.getRight() + 2).withRight (ledBounds.getX() - 2);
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
        keyBounds = {};
        if (keyChar != 0 && top.getWidth() >= 96)
        {
            keyBounds = top.removeFromRight (top.getHeight()).reduced (1);
            top.removeFromRight (4);
        }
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
            keyBounds = {};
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
    rackViewport.setViewedComponent (&rackContents, false);
    rackViewport.setWantsKeyboardFocus (false);
    rackViewport.setScrollBarsShown (false, true);
    rackViewport.setScrollBarThickness (9);
    addChildComponent (rackViewport);
    for (int code = 0; code < BoardStomps::kPedalBase; ++code)
    {
        rack[(size_t) code] = std::make_unique<Stomp> (*this, BoardSlot::None, code);
        auto& parent = code == TrackSlot::Wah ? static_cast<juce::Component&> (*this) : rackContents;
        parent.addChildComponent (*rack[(size_t) code]);
    }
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
        if (engine.stompAssignment (BoardMode::Pedalboard, slot) == code)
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
                                          "\xe2\x80\xa2 Click a switch to switch it, as its footswitch does. GAIN, WHAMMY and DLY TIME aim the pedal; "
                                          "again: back to the wah.\n"
                                          "\xe2\x80\xa2 Click a switch's name to choose what it does (an effect, a plugin insert, a pedal target or nothing).\n"
                                          "\xe2\x80\xa2 Effects on no switch sit in the rack below; their + puts them on a switch.\n"
                                          "\xe2\x80\xa2 Hold BANK \xe2\x96\xb2 / \xe2\x96\xbc: next / previous preset. Hold FUNCTION 1: undo.\n"
                                          "\xe2\x80\xa2 Hold FUNCTION 2: record / overdub the selected track. Tap FUNCTION 2 or Tab: LOOPER.\n"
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
    rackViewport.setVisible (! looper);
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
    setMouseCursor (overChip || function2Box.contains (e.getPosition()) || displayBox.contains (e.getPosition())
                        ? juce::MouseCursor::PointingHandCursor
                                                                        : juce::MouseCursor::NormalCursor);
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
            box->show (nullptr, -1, targetName (target), slotLabel (slot), note, marked);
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

    int count = 0;
    for (int code = 0; code < BoardStomps::kPedalBase; ++code)
    {
        auto& stomp = *rack[(size_t) code];
        const auto state = controller.stompState (code);
        // plugin inserts only when the live track has one there; the wah always sits under
        // the pedal (its sweep), switch or not
        const bool underPedal = code == TrackSlot::Wah;
        const bool visible = underPedal || (! looper && inRack (code) && (BoardStomps::isChain (code) || state >= 0));
        if (stomp.isVisible() != visible)
            stomp.setVisible (visible);
        if (! visible)
            continue;
        count += underPedal ? 0 : 1;
        stomp.show (fxFor (code), state, BoardStomps::isPlugin (code) ? controller.stompName (code) : BoardStomps::name (code),
                    "+", {});
    }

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
                    presetWhere = PresetPage::marker() + "hold " + slotLabel (slot);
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
    if (count != rackCount)
    {
        rackCount = count;
        resized();
    }
    repaint (header);
    repaint (function2Box);
    repaint (displayBox);
    repaint (pedalBox);
}

void PedalboardView::paintFunction2 (juce::Graphics& g) const
{
    // FUNCTION 2: the mode switch (on the Logic board it was WAH; the toe switch plays the wah
    // here). It names the mode a tap goes to; a hold records. Click = tap.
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
    juce::Rectangle<int> keyBounds;
    if (top.getWidth() >= 96)
    {
        keyBounds = top.removeFromRight (top.getHeight()).reduced (1);
        top.removeFromRight (4);
    }
    drawKeyCap (g, keyBounds, key);
    const auto badge = top.removeFromLeft (juce::jmin (top.getWidth(), 110));
    g.setColour (Palette::background.withAlpha (0.6f));
    g.fillRoundedRectangle (badge.toFloat(), 4.0f);
    g.setColour (Palette::textDim);
    g.setFont (uiFont (Type::caption, true));
    const auto f2 = slotLabel (BoardSlot::Function2);
    drawFitted (g, juce::GlyphArrangement::getStringWidth (uiFont (Type::caption, true), f2) + 6.0f > (float) badge.getWidth() ? shortSlotLabel (f2) : f2, badge, juce::Justification::centred, 1);
    if (area.getHeight() >= 20)
        area.removeFromTop (2);
    g.setColour (colour);
    g.setFont (fittedFont (destination, juce::jlimit (12.0f, 30.0f, (float) function2Box.getHeight() / 5.0f * 0.8f), area.getWidth(), true));
    drawFitted (g, destination, area.removeFromTop (juce::jlimit (18, 34, function2Box.getHeight() / 5)), juce::Justification::centred, 1);

    if (area.getHeight() < 14)
        return;
    const auto entry = effectiveBoardEntry (engine.mapping(), BoardSlot::Function2);
    const auto hold = entry.holdFor (shownMode);
    const auto holdText = describeBoardSwitch (engine, &controller, BoardSlot::Function2).hold;
    g.setColour (Palette::textDim);
    g.setFont (uiFont (Type::small));
    if (area.getHeight() < 32)   // small: one line
    {
        drawFitted (g, holdText, area, juce::Justification::centred, 1);
        return;
    }
    drawFitted (g, looper ? "tap: to PEDALBOARD" : "tap: back to LOOPER", area.removeFromTop (16), juce::Justification::centred, 1);
    g.setColour (hold == Action::Cycle ? Palette::recording : Palette::textDim);
    g.setFont (uiFont (Type::small, true));
    drawFitted (g, holdText, area.removeFromTop (16), juce::Justification::centred, 1);
}

void PedalboardView::paintDisplay (juce::Graphics& g) const
{
    // the board's display: the input chain's input and its sound
    const auto body = displayBox.toFloat().reduced (2.0f);
    g.setColour (Palette::accent.withAlpha (0.10f));
    g.fillRoundedRectangle (body, 8.0f);
    g.setColour (Palette::accent.withAlpha (0.4f));
    g.drawRoundedRectangle (body, 8.0f, 1.0f);
    if (displayBox.getHeight() < 64)
    {
        auto info = displayBox.reduced (7, 3);
        g.setColour (Palette::accent);
        g.setFont (uiFont (Type::small, true));
        drawFitted (g, "INPUT FX: " + headline, info.removeFromTop (info.getHeight() / 2), juce::Justification::centredLeft);
        g.setColour (Palette::text);
        g.setFont (uiFont (Type::caption));
        drawFitted (g, shownMode == BoardMode::Loop ? modeLine : sound, info, juce::Justification::centredLeft);
        return;
    }
    auto area = displayBox.reduced (12, 8);
    const auto line = juce::jmax (16, area.getHeight() / 3);
    g.setColour (Palette::accent);
    g.setFont (uiFont (juce::jlimit (14.0f, 26.0f, (float) line * 0.75f), true));
    drawFitted (g, "INPUT FX: " + headline, area.removeFromTop (line), juce::Justification::centredLeft, 1);
    if (shownMode == BoardMode::Loop)   // LOOPER: the mode and the page A-D press, then the sound
    {
        g.setColour (Palette::playing);
        g.setFont (uiFont (juce::jlimit (13.0f, 22.0f, (float) line * 0.65f), true));
        drawFitted (g, modeLine, area.removeFromTop (line), juce::Justification::centredLeft, 1);
    }
    // the preset (gold when the live sound is one of the list) and the switch whose hold recalls it
    const auto size = juce::jlimit (13.0f, 22.0f, (float) line * 0.65f);
    auto presetRow = area.removeFromTop (line);
    const auto whereColour = presetMarked ? presetColour() : Palette::textDim;
    if (shownMode == BoardMode::Loop && presetWhere.isNotEmpty())
    {
        // LOOPER: no spare line, the switch sits at the right of the preset's
        const auto whereFont = uiFont (Type::small, true);
        const auto whereWidth = juce::jmin (presetRow.getWidth() / 2, juce::GlyphArrangement::getStringWidthInt (whereFont, presetWhere) + 8);
        g.setColour (whereColour);
        g.setFont (whereFont);
        drawFitted (g, presetWhere, presetRow.removeFromRight (whereWidth), juce::Justification::centredRight, 1);
    }
    g.setColour (soundIsPreset ? presetColour() : Palette::text);
    g.setFont (uiFont (size, soundIsPreset));
    drawFitted (g, "Preset: " + sound, presetRow, juce::Justification::centredLeft, 1);
    if (shownMode != BoardMode::Loop && presetWhere.isNotEmpty() && area.getHeight() >= 14)
    {
        g.setColour (whereColour);
        g.setFont (uiFont (juce::jlimit (Type::small, 18.0f, size * 0.8f), presetMarked));
        drawFitted (g, presetWhere, area.removeFromTop (line), juce::Justification::centredLeft, 1);
    }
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
        drawFitted (g, pedal.wahPosition ? "Toe: WAH" : "Toe: VOL", info.removeFromTop (16), juce::Justification::centred);
        const auto value = info.removeFromBottom (17);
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
    drawFitted (g, juce::String::fromUTF8 ("TOE: VOL \xe2\x86\x94 WAH"), area.removeFromTop (16), juce::Justification::centred, 1);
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
        g.drawText (wah ? "WAH" : "VOL", box, juce::Justification::centred);
    }
    area.removeFromTop (8);

    g.setColour (Palette::textDim);
    g.setFont (uiFont (Type::small));
    drawFitted (g, "PEDAL", area.removeFromTop (16), juce::Justification::centred, 1);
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
        drawFitted (g, looper ? "Click a switch to press it, as its footswitch does"
                              : "Click a switch to switch it, its name to choose what it does",
                    area, juce::Justification::centredLeft, 1);

    paintFunction2 (g);
    paintDisplay (g);
    paintPedal (g);

    g.setColour (Palette::textQuiet);
    g.setFont (uiFont (Type::caption));
    if (looper)
        paintPresetStrip (g);
    else
        drawFitted (g, rackCount > 0 ? juce::String ("RACK\n(no switch)") : juce::String ("RACK\n(all on switches)"),
                    rackHeading, juce::Justification::centredLeft, 2);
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
                switchName = "Hold " + slotLabel (slot);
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
    // Scroll only the rack if extra inserts would shrink the effect names to a few letters.
    rackViewport.setBounds (strip);
    const int rackWidth = juce::jmax (74, PedalboardLayout::stripItemWidth (layout, rackCount));
    const int rackLength = rackWidth * rackCount;
    rackContents.setSize (rackLength, strip.getHeight() - (rackLength > strip.getWidth() ? rackViewport.getScrollBarThickness() : 0));
    auto rackRow = rackContents.getLocalBounds();
    for (int code = 0; code < (int) rack.size(); ++code)
        if (code != TrackSlot::Wah && rack[(size_t) code]->isVisible())
            rack[(size_t) code]->setBounds (rackRow.removeFromLeft (rackWidth).reduced (2, 0));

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
    rack[(size_t) TrackSlot::Wah]->setBounds (toRect (layout.wah));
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
