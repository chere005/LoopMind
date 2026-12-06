#include "PedalboardView.h"
#include "LoopMindLookAndFeel.h"

namespace lm
{
namespace
{
constexpr auto quiet = juce::dontSendNotification;
constexpr int kMaxKnobs = 4;
const juce::String dot = juce::String::fromUTF8 (" \xc2\xb7 ");

juce::String slotLabel (BoardSlot slot)
{
    return juce::String (juce::CharPointer_UTF8 (boardSlotInfo (slot).label));
}

/** A stompbox colour per effect family (drives warm, modulation cool, ambience violet). */
juce::Colour stompColour (int code)
{
    if (BoardStomps::isPlugin (code))
        return juce::Colour (0xff9aa3b5);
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
} // namespace

//==============================================================================
/** One stompbox: a chain slot (knobs = its parameters, MixerPanel's specs) or a plugin insert. */
class PedalboardView::Stomp final : public juce::Component
{
public:
    Stomp (PedalboardView& view, int stompCode) : owner (view), code (stompCode)
    {
        footswitch.setTooltip ("The footswitch this effect is on: click to put it on another one");
        footswitch.onClick = [this] { owner.showStompMenu (code, footswitch); };
        footswitch.setWantsKeyboardFocus (false);
        footswitch.setMouseClickGrabsKeyboardFocus (false);
        addAndMakeVisible (footswitch);
        for (int p = 0; p < kMaxKnobs; ++p)
        {
            auto& knob = knobs[(size_t) p];
            knob.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            knob.setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
            knob.setWantsKeyboardFocus (false);
            knob.setMouseClickGrabsKeyboardFocus (false);
            knob.setColour (juce::Slider::rotarySliderFillColourId, stompColour (code));
            knob.onValueChange = [this, p]
            {
                const auto parameter = parameters[(size_t) p];
                if (parameter >= 0)
                    owner.controller.setStompParameter (code, parameter, (float) knobs[(size_t) p].getValue());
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
                    owner.controller.setStompParameter (code, parameter, (float) (id - 1));
            };
            addChildComponent (choice);
        }
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
        setTitle (BoardStomps::name (code));
    }

    int getCode() const noexcept { return code; }

    /** `slot`: the chain slot's live settings (nullptr for a plugin). */
    void show (const FxSlotConfig* slot, int stompState, const juce::String& effectName, const juce::String& switches)
    {
        state = stompState;
        name = effectName;
        footswitch.setButtonText (switches.isNotEmpty() ? switches : juce::String ("no switch"));
        footswitch.setColour (juce::TextButton::buttonColourId, switches.isNotEmpty() ? stompColour (code).withAlpha (0.35f)
                                                                                      : Palette::panelLight);
        if (slot != nullptr)
        {
            const auto& info = fxTypeInfo (slot->type);
            int shown = 0;
            for (int p = 0; p < info.numParameters && shown < kMaxKnobs; ++p)
            {
                const auto& spec = info.parameters[(size_t) p];
                if (spec.hidden)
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
                        choice.setSelectedId ((int) std::lround (slot->values[(size_t) p]) + 1, quiet);
                }
                else
                {
                    auto& knob = knobs[i];
                    if (layoutChanged)
                    {
                        knob.setRange (spec.minimum, spec.maximum, spec.step);
                        knob.setDoubleClickReturnValue (true, spec.initial);
                        knob.setTitle (spec.name);
                        const juce::String unit (spec.unit);
                        knob.setTextValueSuffix (unit.isEmpty() || unit == "%" ? unit : " " + unit);
                        knob.setPopupDisplayEnabled (true, true, this);
                    }
                    if (! knob.isMouseButtonDown())
                        knob.setValue (slot->values[(size_t) p], quiet);
                }
            }
            for (int i = shown; i < kMaxKnobs; ++i)
                parameters[(size_t) i] = -1;
            knobCount = shown;
        }
        else
        {
            knobCount = 0;
            parameters.fill (-1);
        }
        for (size_t i = 0; i < (size_t) kMaxKnobs; ++i)
        {
            const bool used = (int) i < knobCount;
            knobs[i].setVisible (used && ! isChoice[i]);
            choices[i].setVisible (used && isChoice[i]);
        }
        resized();
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        const auto colour = stompColour (code);
        const bool on = state == 1;
        const auto body = getLocalBounds().toFloat().reduced (3.0f);
        g.setColour (on ? colour.withAlpha (0.22f) : Palette::panelLight);
        g.fillRoundedRectangle (body, 10.0f);
        g.setColour (on ? colour : Palette::line);
        g.drawRoundedRectangle (body, 10.0f, on ? 2.5f : 1.2f);

        // LED and name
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
        g.setColour (state < 0 ? Palette::textQuiet : (on ? Palette::text : Palette::textDim));
        g.setFont (uiFont (juce::jlimit (13.0f, 20.0f, (float) nameBounds.getHeight() * 0.8f), true));
        g.drawFittedText (name, nameBounds, juce::Justification::centredLeft, 1, 0.7f);

        g.setColour (Palette::textQuiet);
        g.setFont (uiFont (11.5f));
        for (int i = 0; i < knobCount; ++i)
            g.drawFittedText (labels[(size_t) i], labelBounds[(size_t) i], juce::Justification::centred, 1, 0.6f);
        if (state < 0 && BoardStomps::isPlugin (code))
            g.drawFittedText ("empty insert", getLocalBounds().reduced (8).withTrimmedTop (getHeight() / 2),
                              juce::Justification::centredTop, 2);
        if (knobCount == 0 && state >= 0)
        {
            g.setFont (uiFont (13.0f, true));
            g.setColour (on ? colour : Palette::textQuiet);
            g.drawFittedText (on ? "ON" : "OFF", getLocalBounds().withTrimmedTop (getHeight() / 2), juce::Justification::centred, 1);
        }
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (9, 8);
        footswitch.setBounds (area.removeFromTop (juce::jlimit (18, 24, getHeight() / 9)));
        area.removeFromTop (4);
        auto top = area.removeFromTop (juce::jlimit (18, 26, getHeight() / 8));
        ledBounds = top.removeFromLeft (top.getHeight()).reduced (3);
        top.removeFromLeft (6);
        nameBounds = top;
        area.removeFromTop (4);
        if (knobCount == 0)
            return;
        const int columns = knobCount > 1 ? 2 : 1;
        const int rows = (knobCount + columns - 1) / columns;
        const int cellW = area.getWidth() / columns;
        const int cellH = area.getHeight() / juce::jmax (1, rows);
        for (int i = 0; i < knobCount; ++i)
        {
            auto cell = juce::Rectangle<int> (area.getX() + (i % columns) * cellW, area.getY() + (i / columns) * cellH, cellW, cellH).reduced (2);
            labelBounds[(size_t) i] = cell.removeFromBottom (14);
            if (isChoice[(size_t) i])
                choices[(size_t) i].setBounds (cell.withSizeKeepingCentre (cell.getWidth(), juce::jmin (24, cell.getHeight())));
            else
            {
                const auto size = juce::jmin (cell.getWidth(), cell.getHeight());
                knobs[(size_t) i].setBounds (cell.withSizeKeepingCentre (size, size));
            }
        }
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        if (e.mouseWasClicked() && ! e.mods.isPopupMenu())
            owner.controller.toggleStomp (code);
    }

private:
    PedalboardView& owner;
    const int code;
    int state = 0;
    juce::String name;
    juce::TextButton footswitch;
    std::array<juce::Slider, kMaxKnobs> knobs;
    std::array<juce::ComboBox, kMaxKnobs> choices;
    std::array<int, kMaxKnobs> parameters { -1, -1, -1, -1 };
    std::array<bool, kMaxKnobs> isChoice {};
    std::array<juce::String, kMaxKnobs> labels;
    std::array<juce::Rectangle<int>, kMaxKnobs> labelBounds;
    juce::Rectangle<int> ledBounds, nameBounds;
    int knobCount = 0;
};

//==============================================================================
PedalboardView::PedalboardView (Engine& e, BoardController& c) : engine (e), controller (c)
{
    for (int code = 0; code < BoardStomps::kCount; ++code)
    {
        stomps[(size_t) code] = std::make_unique<Stomp> (*this, code);
        addChildComponent (*stomps[(size_t) code]);
    }
    for (size_t i = 0; i < pedalSwitches.size(); ++i)
    {
        auto& button = pedalSwitches[i];
        const auto slot = BoardStomps::kPedalboardSlots[i];
        button.setTooltip ("Choose the effect " + slotLabel (slot) + " switches in PEDALBOARD mode");
        button.onClick = [this, slot, &button] { showSwitchMenu (BoardMode::Pedalboard, slot, button); };
        button.setWantsKeyboardFocus (false);
        button.setMouseClickGrabsKeyboardFocus (false);
        addAndMakeVisible (button);
    }
    for (size_t i = 0; i < quickSwitches.size(); ++i)
    {
        auto& button = quickSwitches[i];
        const auto slot = BoardStomps::kQuickSlots[i];
        button.setTooltip ("Choose the effect " + slotLabel (slot) + " switches in LOOPER mode");
        button.onClick = [this, slot, &button] { showSwitchMenu (BoardMode::Loop, slot, button); };
        button.setWantsKeyboardFocus (false);
        button.setMouseClickGrabsKeyboardFocus (false);
        addAndMakeVisible (button);
    }
    setWantsKeyboardFocus (false);
    setOpaque (true);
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

void PedalboardView::assign (BoardMode mode, BoardSlot slot, int code)
{
    engine.setStompAssignment (mode, slot, code);
    if (onAssignmentsChanged)
        onAssignmentsChanged();
    refresh();
}

void PedalboardView::showSwitchMenu (BoardMode mode, BoardSlot slot, juce::Component& target)
{
    const auto current = engine.stompAssignment (mode, slot);
    juce::PopupMenu menu;
    menu.addSectionHeader (slotLabel (slot) + " in " + boardModeName (mode) + " switches");
    for (int code = 0; code < BoardStomps::kPluginBase; ++code)
        menu.addItem (code + 1, BoardStomps::name (code), true, code == current);
    menu.addSeparator();
    for (int code = BoardStomps::kPluginBase; code < BoardStomps::kCount; ++code)
    {
        const auto state = controller.stompState (code);
        menu.addItem (code + 1, BoardStomps::name (code) + (state >= 0 ? ": " + controller.stompName (code) : juce::String (" (empty)")),
                      true, code == current);
    }
    menu.addSeparator();
    menu.addItem (1000, "Nothing", true, current == BoardStomps::kNone);
    const juce::Component::SafePointer<PedalboardView> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&target), [safe, mode, slot] (int result)
    {
        if (safe == nullptr || result == 0)
            return;
        safe->assign (mode, slot, result == 1000 ? BoardStomps::kNone : result - 1);
    });
}

void PedalboardView::showStompMenu (int code, juce::Component& target)
{
    juce::PopupMenu menu;
    menu.addSectionHeader ("Put " + controller.stompName (code) + " on a PEDALBOARD switch");
    for (size_t i = 0; i < BoardStomps::kPedalboardSlots.size(); ++i)
    {
        const auto slot = BoardStomps::kPedalboardSlots[i];
        const auto current = engine.stompAssignment (BoardMode::Pedalboard, slot);
        menu.addItem ((int) i + 1, slotLabel (slot) + (current != code && current != BoardStomps::kNone ? "   (now " + BoardStomps::name (current) + ")" : juce::String()),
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
    }
}

void PedalboardView::timerCallback()
{
    refresh();
}

void PedalboardView::refresh()
{
    const auto track = controller.liveTrack();
    const auto scene = controller.liveScene();
    const auto chain = toTrackChain (ProjectIO::liveTrackFx (engine, controller.projectInfo(), track, scene)).chain;
    int count = 0;
    for (int code = 0; code < BoardStomps::kCount; ++code)
    {
        auto& stomp = *stomps[(size_t) code];
        const auto state = controller.stompState (code);
        // plugin inserts only when the live track has one there
        const bool visible = BoardStomps::isChain (code) || state >= 0;
        if (stomp.isVisible() != visible)
            stomp.setVisible (visible);
        if (! visible)
            continue;
        ++count;
        const auto* slot = BoardStomps::isChain (code) && code < (int) chain.size() ? &chain[(size_t) code] : nullptr;
        stomp.show (slot, state, controller.stompName (code), switchesFor (code));
    }
    for (size_t i = 0; i < pedalSwitches.size(); ++i)
    {
        const auto slot = BoardStomps::kPedalboardSlots[i];
        const auto code = engine.stompAssignment (BoardMode::Pedalboard, slot);
        pedalSwitches[i].setButtonText (slotLabel (slot) + ": " + (code == BoardStomps::kNone ? juce::String ("-") : controller.stompName (code)));
        pedalSwitches[i].setColour (juce::TextButton::buttonColourId,
                                    controller.stompState (code) == 1 ? stompColour (code).withAlpha (0.4f) : Palette::panelLight);
    }
    for (size_t i = 0; i < quickSwitches.size(); ++i)
    {
        const auto slot = BoardStomps::kQuickSlots[i];
        const auto code = engine.stompAssignment (BoardMode::Loop, slot);
        quickSwitches[i].setButtonText (slotLabel (slot) + ": " + (code == BoardStomps::kNone ? juce::String ("-") : controller.stompName (code)));
    }
    headline = controller.trackLabel (track);
    sound = controller.soundName (track, scene);
    if (count != visibleStomps)
    {
        visibleStomps = count;
        resized();
    }
    repaint (header);
}

void PedalboardView::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
    auto area = header;
    g.setColour (Palette::accent);
    g.setFont (monoFont (22.0f));
    const auto modeText = juce::String ("PEDALBOARD");
    const auto modeWidth = juce::GlyphArrangement::getStringWidthInt (monoFont (22.0f), modeText) + 24;
    auto modeBox = area.removeFromLeft (modeWidth);
    g.setColour (Palette::accent.withAlpha (0.18f));
    g.fillRoundedRectangle (modeBox.toFloat().reduced (0.0f, 4.0f), 6.0f);
    g.setColour (Palette::accent);
    g.drawFittedText (modeText, modeBox, juce::Justification::centred, 1);
    area.removeFromLeft (14);

    const auto track = controller.liveTrack();
    g.setColour (Palette::track (track));
    g.setFont (uiFont (24.0f, true));
    const auto liveText = "LIVE: " + headline;
    const auto liveWidth = juce::GlyphArrangement::getStringWidthInt (uiFont (24.0f, true), liveText) + 16;
    g.drawFittedText (liveText, area.removeFromLeft (liveWidth), juce::Justification::centredLeft, 1);
    g.setColour (Palette::text);
    g.setFont (uiFont (20.0f));
    const auto presetText = juce::String ("Preset: ") + sound;
    const auto presetWidth = juce::GlyphArrangement::getStringWidthInt (uiFont (20.0f), presetText) + 16;
    g.drawFittedText (presetText, area.removeFromLeft (juce::jmin (presetWidth, area.getWidth() / 2)), juce::Justification::centredLeft, 1);

    g.setColour (Palette::textDim);
    g.setFont (uiFont (13.0f));
    g.drawFittedText (juce::String::fromUTF8 ("Click a stompbox: on / off \xc2\xb7 its switch badge: move it to a footswitch \xc2\xb7 "
                                              "FUNCTION 1 records / overdubs (hold: undo) \xc2\xb7 hold BANK \xe2\x96\xb2 / \xe2\x96\xbc: preset "
                                              "\xe2\x96\xb2 / \xe2\x96\xbc \xc2\xb7 tap FUNCTION 2 or Tab: LOOPER"),
                      area, juce::Justification::centredRight, 2, 0.8f);

    g.setColour (Palette::textQuiet);
    g.setFont (monoFont (12.0f));
    g.drawText ("FOOTSWITCHES (PEDALBOARD)", footswitchHeading, juce::Justification::centredLeft);
    g.drawText ("LOOPER QUICK SWITCHES", quickHeading, juce::Justification::centredLeft);
}

void PedalboardView::resized()
{
    auto area = getLocalBounds().reduced (12, 8);
    header = area.removeFromTop (44);
    area.removeFromTop (6);

    auto footer = area.removeFromBottom (juce::jlimit (60, 76, getHeight() / 6));
    area.removeFromBottom (6);
    {
        auto pedalRow = footer.removeFromTop (footer.getHeight() / 2);
        footswitchHeading = pedalRow.removeFromLeft (200);
        const auto width = pedalRow.getWidth() / (int) pedalSwitches.size();
        for (auto& button : pedalSwitches)
            button.setBounds (pedalRow.removeFromLeft (width).reduced (2, 3));
        quickHeading = footer.removeFromLeft (200);
        const auto quickWidth = juce::jmin (footer.getWidth() / (int) quickSwitches.size(), width * 2);
        for (auto& button : quickSwitches)
            button.setBounds (footer.removeFromLeft (quickWidth).reduced (2, 3));
    }

    // the chain in order, at most two rows
    const auto count = juce::jmax (1, visibleStomps);
    const auto columns = juce::jmax (8, (count + 1) / 2);
    const auto rows = (count + columns - 1) / columns;
    const auto cellW = area.getWidth() / columns;
    const auto cellH = area.getHeight() / rows;
    int index = 0;
    for (auto& stomp : stomps)
    {
        if (! stomp->isVisible())
            continue;
        stomp->setBounds (area.getX() + (index % columns) * cellW, area.getY() + (index / columns) * cellH, cellW, cellH);
        ++index;
    }
}
} // namespace lm
