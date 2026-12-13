#include "PedalboardEditor.h"

#include "PedalboardFbvPort.h"
#include "engine/NamModel.h"
#include "ui/PedalboardPaint.h"

namespace lm
{
using namespace PedalboardPaint;

namespace
{
constexpr auto quiet = juce::dontSendNotification;
constexpr int kAssignNone = 99, kAssignBase = 100;
const juce::Colour kLiveGreen { 0xff3ddc97 };

juce::String valueText (const FxParameterSpec& spec, float v)
{
    const juce::String unit (spec.unit);
    if (spec.choices != nullptr)
        return spec.choices[juce::jlimit (0, spec.numChoices - 1, (int) std::lround (v))];
    const auto number = spec.step >= 1.0f ? juce::String ((int) std::lround (v)) : juce::String (v, std::abs (v) >= 100.0f ? 0 : 1);
    return unit.isEmpty() ? number : (unit == "%" ? number + unit : number + " " + unit);
}

/** The first few knobs of an effect as the switch prints them: the Amp its Gain, Gate, Master. */
std::vector<int> knobsOf (FxType type)
{
    std::vector<int> order;
    if (type == FxType::Amp)
        order = { AmpParam::Gain, AmpParam::Gate, AmpParam::Master };
    else if (type == FxType::Whammy)
        order = { WhammyParam::Mode, WhammyParam::Mix, WhammyParam::Pedal };
    const auto& info = fxTypeInfo (type);
    for (int p = 0; p < info.numParameters && order.size() < 3; ++p)
        if (! info.parameters[(size_t) p].hidden && std::find (order.begin(), order.end(), p) == order.end())
            order.push_back (p);
    return order;
}
} // namespace

//==============================================================================
/** One footswitch tile. */
class PedalboardEditor::Tile final : public juce::Component
{
public:
    Tile (PedalboardEditor& e, BoardSlot s) : editor (e), slot (s)
    {
        badge.setTooltip ("Choose what " + slotLabel (slot) + " does");
        badge.onClick = [this] { editor.showAssignMenu (slot, badge); };
        badge.setWantsKeyboardFocus (false);
        addAndMakeVisible (badge);
        edit.setTooltip ("The effect's settings (or right-click the switch)");
        edit.onClick = [this] { editor.showEffectPanel (effectCode(), edit); };
        edit.setWantsKeyboardFocus (false);
        addChildComponent (edit);
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
        setTitle (slotLabel (slot));
    }

    int code() const { return editor.owner.pedalboard().assignments()[(size_t) BoardMode::Pedalboard][(size_t) slot]; }
    int effectCode() const { return effectCodeOf (code()); }

    void refresh()
    {
        auto& core = editor.owner.pedalboard();
        const auto c = code();
        const auto newState = core.stompState (slot);
        const auto effect = effectCode();
        juce::String newText;
        std::array<juce::String, 3> newLines;
        if (effect >= 0)
            if (const auto fx = core.readEffect (effect))
            {
                const auto& info = fxTypeInfo (fx->type);
                int line = 0;
                const auto only = BoardStomps::isPedal (c) && (BoardStomps::pedalAim (c) == PedalAim::Gain || BoardStomps::pedalAim (c) == PedalAim::DelayTime)
                                      ? BoardStomps::pedalParameter (BoardStomps::pedalAim (c)) : -1;
                for (const auto p : knobsOf (fx->type))
                    if (line < 3 && (only < 0 || p == only))
                        newLines[(size_t) line++] = juce::String (info.parameters[(size_t) p].name) + "  " + valueText (info.parameters[(size_t) p], fx->values[(size_t) p]);
            }
        sticker = BoardStomps::sticker (c);
        // STOMP-REVERB hold the page's presets: by name, the current one marked
        bool newMarked = false;
        auto newHold = holdNote();
        if (slot >= BoardSlot::Stomp && slot <= BoardSlot::Reverb)
        {
            const auto pageSlot = (int) slot - (int) BoardSlot::Stomp;
            newHold = PresetPage::holdText (editor.presetSlots, pageSlot);
            newMarked = pageSlot == editor.presetSlots.selected;
        }
        if (newState != state || newLines != lines || newHold != hold || newMarked != holdMarked)
        {
            state = newState;
            lines = newLines;
            hold = newHold;
            holdMarked = newMarked;
            repaint();
        }
        badge.setButtonText (slotLabel (slot));
        badge.setColour (juce::TextButton::buttonColourId, stompColour (c).withAlpha (0.30f));
        edit.setVisible (effect >= 0 && getHeight() >= 96);
    }

    void paint (juce::Graphics& g) override
    {
        const auto c = code();
        const auto colour = stompColour (c);
        const bool on = state == 1;
        const auto body = getLocalBounds().toFloat().reduced (2.0f);
        g.setColour (on ? colour.withAlpha (0.22f) : Palette::panelLight);
        g.fillRoundedRectangle (body, 10.0f);
        g.setColour (on ? colour : Palette::line);
        g.drawRoundedRectangle (body, 10.0f, on ? 2.5f : 1.2f);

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
        drawBigName (g, sticker, stickerBounds, juce::jlimit (12.0f, 30.0f, (float) stickerBounds.getHeight() * 0.8f),
                     juce::Justification::centred);
        drawHoldLine (g, hold, noteBounds, holdMarked, uiFont (Type::caption), Palette::textQuiet);
        g.setFont (uiFont (Type::small));
        int y = restBounds.getY();
        for (const auto& text : lines)
            if (text.isNotEmpty() && y + 15 <= restBounds.getBottom())
            {
                g.setColour (on ? Palette::textDim : Palette::textQuiet);
                drawFitted (g, text, restBounds.getX(), y, restBounds.getWidth(), 15, juce::Justification::centred, 1);
                y += 15;
            }
        if (lines[0].isEmpty() && ! restBounds.isEmpty())
        {
            g.setFont (uiFont (Type::small, true));
            g.setColour (on ? colour : Palette::textQuiet);
            const auto c2 = code();
            drawFitted (g, state < 0 ? juce::String (BoardStomps::isPreset (c2) ? "press to recall" : "no effect")
                                     : (on ? (BoardStomps::isPedal (c2) ? juce::String::fromUTF8 ("PEDAL \xe2\x86\x90") : juce::String ("ON"))
                                           : juce::String ("OFF")),
                        restBounds.withHeight (juce::jmin (restBounds.getHeight(), 22)), juce::Justification::centred, 1);
        }
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (9, 7);
        auto top = area.removeFromTop (juce::jlimit (18, 24, getHeight() / 7));
        ledBounds = top.removeFromRight (top.getHeight()).reduced (2);
        top.removeFromRight (6);
        badge.setBounds (top.removeFromLeft (juce::jmin (top.getWidth(), 110)));
        area.removeFromTop (2);
        stickerBounds = area.removeFromTop (juce::jlimit (18, 34, getHeight() / 5));
        noteBounds = hold.isNotEmpty() ? area.removeFromTop (14) : juce::Rectangle<int>();
        if (getHeight() >= 96)
            edit.setBounds (area.removeFromBottom (18).removeFromRight (48));
        area.removeFromTop (2);
        restBounds = area;
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu())
        {
            if (effectCode() >= 0)
                editor.showEffectPanel (effectCode(), *this);
            return;
        }
        if (e.mouseWasClicked())
        {
            editor.goLive();   // pressing a switch plays this instance
            editor.owner.pedalboard().pressSlot (slot);
        }
    }

private:
    /** The hold line by the switch alone (STOMP-REVERB: "preset 1-4" until refresh() names the page's presets). */
    juce::String holdNote() const
    {
        if (slot == BoardSlot::BankUp)   return juce::String::fromUTF8 ("hold: preset \xe2\x96\xb2");
        if (slot == BoardSlot::BankDown) return juce::String::fromUTF8 ("hold: preset \xe2\x96\xbc");
        if (slot >= BoardSlot::Stomp && slot <= BoardSlot::Reverb)   // preset 1-4 of the current page
            return "hold: preset " + juce::String ((int) slot - (int) BoardSlot::Stomp + 1);
        return {};
    }

    PedalboardEditor& editor;
    const BoardSlot slot;
    int state = 0;
    juce::String sticker, hold = holdNote();
    bool holdMarked = false;
    std::array<juce::String, 3> lines;
    juce::TextButton badge, edit { "EDIT" };
    juce::Rectangle<int> ledBounds, stickerBounds, noteBounds, restBounds;
};

//==============================================================================
/** An effect on no switch, in the rack strip: click switches it, its settings on right-click. */
class PedalboardEditor::RackChip final : public juce::Component
{
public:
    RackChip (PedalboardEditor& e, int effectCode) : editor (e), code (effectCode)
    {
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
        setTitle (BoardStomps::name (code));
    }

    void refresh()
    {
        auto& core = editor.owner.pedalboard();
        const auto next = BoardStomps::chainType (code) == FxType::Wah ? (core.effectState (code) < 0 ? -1 : (core.wahLatched() ? 1 : 0))
                                                                         : core.effectState (code);
        if (next != state)
        {
            state = next;
            repaint();
        }
    }

    void paint (juce::Graphics& g) override
    {
        const auto colour = stompColour (code);
        const bool on = state == 1;
        const auto body = getLocalBounds().toFloat().reduced (2.0f);
        g.setColour (on ? colour.withAlpha (0.22f) : Palette::panelLight);
        g.fillRoundedRectangle (body, 7.0f);
        g.setColour (on ? colour : Palette::line);
        g.drawRoundedRectangle (body, 7.0f, on ? 2.5f : 1.2f);
        g.setColour (on ? Palette::text : Palette::textDim);
        g.setFont (uiFont (14.0f, true));
        drawFitted (g, BoardStomps::sticker (code), getLocalBounds().reduced (8, 4).removeFromTop (22), juce::Justification::centredLeft, 1);
        g.setColour (on ? colour : Palette::textQuiet);
        g.setFont (uiFont (Type::small, true));
        drawFitted (g, on ? "ON" : "OFF", getLocalBounds().reduced (8, 4).removeFromBottom (18), juce::Justification::centredLeft, 1);
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu())
        {
            juce::PopupMenu menu;
            menu.addItem (1, "Settings...");
            menu.addSeparator();
            juce::PopupMenu onSwitch;
            for (const auto slot : BoardStomps::kPedalboardSlots)
                onSwitch.addItem (100 + (int) slot, slotLabel (slot));
            menu.addSubMenu ("Put on switch", onSwitch);
            menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this), [this] (int result)
            {
                if (result == 1)
                    editor.showEffectPanel (code, *this);
                else if (result >= 100)
                    editor.owner.assign ((BoardSlot) (result - 100), code);
            });
            return;
        }
        if (e.mouseWasClicked())
        {
            editor.goLive();
            editor.owner.pedalboard().pressEffect (code);
        }
    }

private:
    PedalboardEditor& editor;
    int code, state = 0;
};

//==============================================================================
/** An effect's settings: on / off, mix and every parameter. */
class PedalboardEditor::EffectPanel final : public juce::Component
{
public:
    EffectPanel (PedalboardCore& pedalboardCore, int effectCode) : core (pedalboardCore), code (effectCode)
    {
        const auto fx = core.readEffect (code);
        if (! fx)
            return;
        const auto& info = fxTypeInfo (fx->type);
        title = BoardStomps::name (code);
        addAndMakeVisible (on);
        on.setButtonText ("On");
        on.setToggleState (! fx->bypassed, quiet);
        on.onClick = [this]
        {
            if (auto slot = core.readEffect (code))
            {
                slot->bypassed = ! on.getToggleState();
                core.setEffect (code, *slot);
            }
        };
        addRow ("Mix", 0.0, 1.0, 0.01, fx->mix, -1, nullptr);
        for (int p = 0; p < info.numParameters; ++p)
        {
            const auto& spec = info.parameters[(size_t) p];
            if (! spec.hidden)
                addRow (spec.name, spec.minimum, spec.maximum, spec.step, fx->values[(size_t) p], p, &spec);
        }
        setSize (330, 44 + (int) rows.size() * 30);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (Palette::panel);
        g.setColour (Palette::text);
        g.setFont (uiFont (Type::label, true));
        g.drawText (title, 12, 8, getWidth() - 100, 26, juce::Justification::centredLeft);
    }

    void resized() override
    {
        on.setBounds (getWidth() - 70, 10, 58, 24);
        int y = 40;
        for (auto& row : rows)
        {
            row->label.setBounds (10, y, 96, 26);
            if (row->choice != nullptr)
                row->choice->setBounds (110, y + 2, getWidth() - 122, 22);
            else
                row->slider.setBounds (106, y, getWidth() - 114, 26);
            y += 30;
        }
    }

private:
    struct Row
    {
        juce::Label label;
        juce::Slider slider;
        std::unique_ptr<juce::ComboBox> choice;
        int parameter = -1;   // -1 = the mix
    };

    void addRow (const char* name, double lo, double hi, double step, float value, int parameter, const FxParameterSpec* spec)
    {
        auto row = std::make_unique<Row>();
        row->parameter = parameter;
        row->label.setText (name, quiet);
        row->label.setFont (uiFont (Type::small));
        row->label.setColour (juce::Label::textColourId, Palette::textDim);
        addAndMakeVisible (row->label);
        auto* raw = row.get();
        if (spec != nullptr && spec->choices != nullptr)
        {
            row->choice = std::make_unique<juce::ComboBox>();
            for (int c = 0; c < spec->numChoices; ++c)
                row->choice->addItem (spec->choices[c], c + 1);
            row->choice->setSelectedId ((int) std::lround (value) + 1, quiet);
            row->choice->onChange = [this, raw] { set (raw->parameter, (float) (raw->choice->getSelectedId() - 1)); };
            addAndMakeVisible (*row->choice);
        }
        else
        {
            row->slider.setSliderStyle (juce::Slider::LinearHorizontal);
            row->slider.setRange (lo, hi, step);
            row->slider.setValue (value, quiet);
            row->slider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 70, 20);
            row->slider.setColour (juce::Slider::trackColourId, stompColour (code));
            if (spec != nullptr)
            {
                const juce::String unit (spec->unit);
                row->slider.setTextValueSuffix (unit.isEmpty() || unit == "%" ? unit : " " + unit);
                row->slider.setDoubleClickReturnValue (true, spec->initial);
            }
            row->slider.onValueChange = [this, raw] { set (raw->parameter, (float) raw->slider.getValue()); };
            addAndMakeVisible (row->slider);
        }
        rows.push_back (std::move (row));
    }

    void set (int parameter, float value)
    {
        auto slot = core.readEffect (code);
        if (! slot)
            return;
        if (parameter < 0)
            slot->mix = value;
        else
            slot->values[(size_t) parameter] = value;
        core.setEffect (code, *slot);
    }

    PedalboardCore& core;
    int code;
    juce::String title;
    juce::ToggleButton on;
    std::vector<std::unique_ptr<Row>> rows;
};

//==============================================================================
PedalboardEditor::PedalboardEditor (PedalboardProcessor& p)
    : AudioProcessorEditor (p), owner (p)
{
    setLookAndFeel (&look);
    setSize (kWidth, kHeight);

    addAndMakeVisible (liveButton);
    liveButton.onClick = [this] { goLive(); };
    liveButton.setTooltip ("Make this instance the live one: it answers the FBV's own port. "
                           "A switch or the host's MIDI arriving here does the same.");
    listenToggle.setToggleState (owner.listensDirect(), quiet);
    listenToggle.onClick = [this]
    {
        owner.setListenDirect (listenToggle.getToggleState());
        say (listenToggle.getToggleState() ? "Listening to the FBV on its own MIDI port (the live instance answers it)."
                                           : "Not listening to the FBV directly: only MIDI the host sends reaches this plugin.");
    };
    listenToggle.setTooltip ("On macOS the FBV's MIDI port is shared, so this plugin can hear it whatever track is selected. "
                             "On Windows the DAW owns the port: leave this off and route the FBV's MIDI to the plugin in the DAW "
                             "(Audacity passes no MIDI to effects, so it is on there by default).");
    addAndMakeVisible (listenToggle);
    addAndMakeVisible (namMenu);
    namMenu.onClick = [this] { showNamMenu(); };
    namMenu.setTooltip ("Your own Neural Amp Modeler capture (.nam). LoopMind Pedalboard never ships one.");
    addAndMakeVisible (presetMenu);
    presetMenu.onClick = [this] { showPresetMenu(); };
    addAndMakeVisible (importButton);
    importButton.onClick = [this] { importPreset(); };
    addAndMakeVisible (exportButton);
    exportButton.onClick = [this] { exportPreset(); };
    addAndMakeVisible (mappingMenu);
    mappingMenu.onClick = [this] { showMappingMenu(); };

    for (size_t i = 0; i < tiles.size(); ++i)
    {
        tiles[i] = std::make_unique<Tile> (*this, BoardStomps::kPedalboardSlots[i]);
        addAndMakeVisible (*tiles[i]);
    }
    rebuildRack();
    resized();
    timerCallback();
    startTimerHz (15);
}

PedalboardEditor::~PedalboardEditor()
{
    stopTimer();
    setLookAndFeel (nullptr);
}

void PedalboardEditor::say (const juce::String& message)
{
    notice = message;
    noticeUntil = (juce::int64) juce::Time::getMillisecondCounter() + 7000;
    repaint();
}

void PedalboardEditor::goLive()
{
    owner.makeLive();
}

//==============================================================================
void PedalboardEditor::rebuildRack()
{
    // the effects no switch (and no pedal target) reaches
    std::vector<int> codes;
    const auto& table = owner.pedalboard().assignments();
    const auto chain = owner.pedalboard().currentChain();
    for (int code : chain.codes)
    {
        bool onSwitch = false;
        for (const auto slot : BoardStomps::kPedalboardSlots)
            if (effectCodeOf (table[(size_t) BoardMode::Pedalboard][(size_t) slot]) == code)
                onSwitch = true;
        if (! onSwitch)
            codes.push_back (code);
    }
    if (codes == rackCodes && ! rack.empty())
        return;
    rackCodes = codes;
    rack.clear();
    for (const auto code : codes)
    {
        rack.push_back (std::make_unique<RackChip> (*this, code));
        addAndMakeVisible (*rack.back());
    }
    layoutChildren();
}

void PedalboardEditor::layoutChildren()
{
    const auto& strip = stripBox;
    if (rack.empty() || strip.isEmpty())
        return;
    const auto width = std::min (140, strip.getWidth() / (int) rack.size());
    // two rows when the effects do not fit in one
    const bool twoRows = width < 84 || strip.getHeight() >= 96;
    const auto perRow = twoRows ? ((int) rack.size() + 1) / 2 : (int) rack.size();
    const auto chipW = std::min (150, strip.getWidth() / std::max (1, perRow));
    const auto chipH = twoRows ? strip.getHeight() / 2 : strip.getHeight();
    for (int i = 0; i < (int) rack.size(); ++i)
    {
        const auto col = twoRows ? i % perRow : i;
        const auto row = twoRows ? i / perRow : 0;
        rack[(size_t) i]->setBounds (strip.getX() + col * chipW, strip.getY() + row * chipH, chipW, chipH);
    }
}

void PedalboardEditor::resized()
{
    barArea = getLocalBounds().removeFromTop (kBarHeight);
    auto inner = getLocalBounds().withTrimmedTop (kBarHeight);
    const auto l = PedalboardLayout::compute (inner.getWidth(), inner.getHeight());
    layout = l;
    const auto shift = [&] (const PedalboardLayout::Box& box)
    {
        return toRect (box).translated (inner.getX(), inner.getY());
    };
    pedalBox = shift (l.pedal);
    wahBox = shift (l.wah);
    displayBox = shift (l.display);
    stripBox = shift (l.strip);
    stripHeading = shift (l.stripHeading);
    function2Box = shift (l.cells[(size_t) BoardSlot::Function2]);

    // the top bar
    auto bar = barArea.reduced (12, 7);
    liveButton.setBounds (bar.removeFromLeft (100));
    bar.removeFromLeft (10);
    bar.removeFromLeft (230);   // the status text
    namMenu.setBounds (bar.removeFromRight (300));
    bar.removeFromRight (12);
    listenToggle.setBounds (bar.removeFromRight (230));

    // the header: title box, preset list, import / export, FBV mapping
    auto header = shift (l.header);
    titleBox = header.removeFromLeft (150);
    header.removeFromLeft (8);
    presetMenu.setBounds (header.removeFromLeft (330));
    header.removeFromLeft (8);
    importButton.setBounds (header.removeFromLeft (130));
    header.removeFromLeft (6);
    exportButton.setBounds (header.removeFromLeft (130));
    mappingMenu.setBounds (header.removeFromRight (150));

    for (size_t i = 0; i < tiles.size(); ++i)
        if (tiles[i] != nullptr)   // setSize in the constructor calls resized before they exist
            tiles[i]->setBounds (shift (l.cells[(size_t) BoardStomps::kPedalboardSlots[i]]));
    layoutChildren();
}

//==============================================================================
juce::String PedalboardEditor::statusLine() const
{
    const auto count = owner.instanceCount();
    juce::String text = owner.isLive() ? "Live" : "Not live";
    if (count > 1)
        text += " (" + juce::String (count) + " instances linked)";
    return text;
}

void PedalboardEditor::timerCallback()
{
    const auto& live = PedalboardLive::shared();
    if (owner.revision() != shownRevision || live.revision() != shownLive)
    {
        shownRevision = owner.revision();
        shownLive = live.revision();
        listenToggle.setToggleState (owner.listensDirect(), quiet);
        rebuildRack();
        resized();
    }
    presetSlots = PresetPage::slots (owner.presets(), owner.presetPage(), owner.presetIndex());
    for (auto& tile : tiles)
        tile->refresh();
    for (auto& chip : rack)
        chip->refresh();

    const bool isLive = owner.isLive();
    liveButton.setButtonText (isLive ? "LIVE" : "Go live");
    liveButton.setColour (juce::TextButton::buttonColourId, isLive ? kLiveGreen.withAlpha (0.85f) : Palette::panelLight);
    liveButton.setColour (juce::TextButton::textColourOffId, isLive ? Palette::background : Palette::text);
    namMenu.setButtonText ("NAM: " + (owner.namFile() == juce::File() ? juce::String ("none chosen") : owner.namFile().getFileNameWithoutExtension()));
    presetMenu.setButtonText (owner.presetName());
    repaint();
}

void PedalboardEditor::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);

    // the bar: live state, status
    g.setColour (Palette::panel);
    g.fillRect (barArea);
    g.setColour (Palette::line);
    g.drawLine (0.0f, (float) barArea.getBottom() - 0.5f, (float) getWidth(), (float) barArea.getBottom() - 0.5f);
    const bool isLive = owner.isLive();
    auto textArea = juce::Rectangle<int> (liveButton.getRight() + 12, barArea.getY() + 4, 230, barArea.getHeight() - 8);
    g.setColour (isLive ? kLiveGreen : Palette::textDim);
    g.setFont (uiFont (Type::body, true));
    drawFitted (g, statusLine(), textArea.removeFromTop (20), juce::Justification::centredLeft, 1);
    g.setColour (Palette::textQuiet);
    g.setFont (uiFont (Type::caption));
    const auto now = (juce::int64) juce::Time::getMillisecondCounter();
    juce::String second;
    if (now < noticeUntil)
        second = notice;
    else
    {
        const auto& port = PedalboardFbvPort::shared();
        second = PedalboardState::fbvStatusText (owner.listensDirect(), port.foundPorts(), port.openPorts(), port.openPortNames());
    }
    // the second row may use the gap up to the FBV toggle
    drawFitted (g, second, textArea.withRight (juce::jmax (textArea.getRight(), listenToggle.getX() - 8)),
                juce::Justification::centredLeft, 1);

    // the header's mode title box
    g.setColour (Palette::panelLight);
    g.fillRoundedRectangle (titleBox.toFloat(), 8.0f);
    g.setColour (Palette::accent);
    g.drawRoundedRectangle (titleBox.toFloat(), 8.0f, 1.5f);
    g.setColour (Palette::text);
    g.setFont (uiFont (Type::label, true));
    drawFitted (g, "PEDALBOARD", titleBox.reduced (8, 0), juce::Justification::centred, 1);

    // FUNCTION 2 is the app's LOOPER / PEDALBOARD switch: the plugin has no looper
    g.setColour (Palette::cellEmpty);
    g.fillRoundedRectangle (function2Box.toFloat().reduced (2.0f), 10.0f);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (function2Box.toFloat().reduced (2.0f), 10.0f, 1.0f);
    g.setColour (Palette::textQuiet);
    g.setFont (uiFont (Type::caption, true));
    drawFitted (g, "FUNCTION 2", function2Box.reduced (10, 8).removeFromTop (18), juce::Justification::centredLeft, 1);
    g.setFont (uiFont (Type::small));
    drawFitted (g, "LOOPER switch: not in this plugin (no looping)", function2Box.reduced (10, 8).withTrimmedTop (26),
               juce::Justification::centred, 3);

    paintDisplay (g);
    paintPedal (g);

    // the rack strip
    g.setColour (Palette::textQuiet);
    g.setFont (uiFont (Type::caption, true));
    drawFitted (g, "RACK (no switch)", stripHeading, juce::Justification::centredLeft, 2);
    if (rack.empty())
    {
        g.setColour (Palette::textQuiet);
        g.setFont (uiFont (Type::small));
        drawFitted (g, "Every effect is on a switch. A chip's right-click puts it on one, or a switch badge frees it.", stripBox,
                    juce::Justification::centredLeft, 2);
    }
}

void PedalboardEditor::paintDisplay (juce::Graphics& g) const
{
    const auto box = displayBox.toFloat();
    g.setColour (Palette::panel);
    g.fillRoundedRectangle (box, 10.0f);
    const bool isLive = owner.isLive();
    g.setColour (isLive ? kLiveGreen.withAlpha (0.8f) : Palette::line);
    g.drawRoundedRectangle (box, 10.0f, isLive ? 2.0f : 1.2f);
    auto area = displayBox.reduced (12, 8);
    g.setColour (isLive ? kLiveGreen : Palette::textDim);
    g.setFont (uiFont (Type::headline, true));
    drawFitted (g, isLive ? "LIVE" : "STANDBY", area.removeFromTop (juce::jmin (36, area.getHeight() / 2)), juce::Justification::centredLeft, 1);
    // the preset (gold when it is one of the list) and the switch whose hold recalls it
    auto presetRow = area.removeFromTop (20);
    if (presetSlots.selected >= 0)
    {
        const auto where = PresetPage::marker() + "hold " + slotLabel ((BoardSlot) ((int) BoardSlot::Stomp + presetSlots.selected));
        const auto font = uiFont (Type::small, true);
        g.setColour (presetColour());
        g.setFont (font);
        drawFitted (g, where, presetRow.removeFromRight (juce::jmin (presetRow.getWidth() / 2, juce::GlyphArrangement::getStringWidthInt (font, where) + 8)),
                    juce::Justification::centredRight, 1);
    }
    g.setColour (presetSlots.current >= 0 ? presetColour() : Palette::text);
    g.setFont (uiFont (Type::body, true));
    drawFitted (g, owner.presetName(), presetRow, juce::Justification::centredLeft, 1);
    g.setColour (Palette::textQuiet);
    g.setFont (uiFont (Type::caption));
    drawFitted (g, isLive ? "answers the FBV's own port"
                          : "plays its own sound: Go live, or press a switch here, to answer the FBV",
                area, juce::Justification::topLeft, 2);
}

juce::String PedalboardEditor::pedalValueText() const
{
    const auto& core = owner.pedalboard();
    const auto v = core.pedalPosition();
    if (! core.pedalIsWah())
        return "VOL " + juce::String (juce::roundToInt (v * v * 100.0f)) + "%";
    switch (core.pedalAim())
    {
        case PedalAim::Gain:      return "GAIN " + juce::String (fxTypeInfo (FxType::Drive).parameters[DriveParam::Drive].minimum
                                                                  + v * (fxTypeInfo (FxType::Drive).parameters[DriveParam::Drive].maximum
                                                                         - fxTypeInfo (FxType::Drive).parameters[DriveParam::Drive].minimum), 1) + " dB";
        case PedalAim::DelayTime: return "DLY " + juce::String (juce::roundToInt (kPedalDelayMinMs + v * (kPedalDelayMaxMs - kPedalDelayMinMs))) + " ms";
        case PedalAim::Whammy:    return "WHAMMY " + juce::String (juce::roundToInt (v * 100.0f)) + "%";
        default:                  return "WAH " + juce::String (juce::roundToInt (v * 100.0f)) + "%";
    }
}

void PedalboardEditor::paintPedal (juce::Graphics& g) const
{
    const auto& core = owner.pedalboard();
    const bool wah = core.pedalIsWah();
    const auto colour = wah ? stompColour (BoardStomps::pedalCode (core.pedalAim())) : Palette::accent;
    auto area = pedalBox;
    g.setColour (Palette::panelLight);
    g.fillRoundedRectangle (area.toFloat(), 10.0f);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (area.toFloat(), 10.0f, 1.2f);
    area.reduce (10, 8);
    g.setColour (Palette::textDim);
    g.setFont (uiFont (Type::caption, true));
    drawFitted (g, juce::String ("PEDAL ") + (wah ? "WAH position" : "VOL position"), area.removeFromTop (16), juce::Justification::centred, 1);
    auto label = area.removeFromBottom (20);
    auto track = area.reduced (area.getWidth() / 4, 4);
    g.setColour (Palette::background);
    g.fillRoundedRectangle (track.toFloat(), 8.0f);
    const auto filled = track.withTrimmedTop (juce::roundToInt ((1.0f - core.pedalPosition()) * (float) track.getHeight()));
    g.setColour (colour.withAlpha (0.8f));
    g.fillRoundedRectangle (filled.toFloat(), 8.0f);
    g.setColour (Palette::text);
    g.setFont (uiFont (Type::small, true));
    drawFitted (g, pedalValueText(), label, juce::Justification::centred, 1);

    // under the sweep: what the pedal plays and the latched wah
    auto w = wahBox;
    g.setColour (Palette::cellEmpty);
    g.fillRoundedRectangle (w.toFloat(), 10.0f);
    w.reduce (8, 6);
    g.setColour (Palette::textQuiet);
    g.setFont (uiFont (Type::caption, true));
    drawFitted (g, "PEDAL PLAYS", w.removeFromTop (14), juce::Justification::centred, 1);
    g.setColour (stompColour (BoardStomps::pedalCode (core.pedalAim())));
    g.setFont (uiFont (Type::body, true));
    drawFitted (g, pedalAimLabel (core.pedalAim()), w.removeFromTop (22), juce::Justification::centred, 1);
    g.setColour (Palette::textQuiet);
    g.setFont (uiFont (Type::caption));
    drawFitted (g, juce::String (core.wahLatched() ? "wah latched" : "click the label: WAH / VOL"), w, juce::Justification::centred, 2);
}

void PedalboardEditor::movePedalTo (juce::Point<int> point)
{
    const auto track = pedalBox.reduced (10, 8).withTrimmedTop (16).withTrimmedBottom (20).reduced (0, 4);
    const auto v = juce::jlimit (0.0f, 1.0f, 1.0f - (float) (point.y - track.getY()) / (float) std::max (1, track.getHeight()));
    owner.pedalboard().movePedal (v, owner.pedalboard().pedalIsWah());
}

void PedalboardEditor::mouseDown (const juce::MouseEvent& e)
{
    const auto p = e.getPosition();
    if (pedalBox.contains (p))
    {
        goLive();
        if (p.y < pedalBox.getY() + 26)   // the position label: the toe switch
        {
            owner.pedalboard().movePedal (owner.pedalboard().pedalPosition(), ! owner.pedalboard().pedalIsWah());
            return;
        }
        draggingPedal = true;
        movePedalTo (p);
    }
    else if (wahBox.contains (p))
    {
        goLive();
        owner.pedalboard().movePedal (owner.pedalboard().pedalPosition(), ! owner.pedalboard().pedalIsWah());
    }
}

void PedalboardEditor::mouseDrag (const juce::MouseEvent& e)
{
    if (draggingPedal)
        movePedalTo (e.getPosition());
}

void PedalboardEditor::mouseUp (const juce::MouseEvent&)
{
    draggingPedal = false;
}

//==============================================================================
void PedalboardEditor::showAssignMenu (BoardSlot slot, juce::Component& target)
{
    juce::PopupMenu menu;
    const auto current = owner.pedalboard().assignments()[(size_t) BoardMode::Pedalboard][(size_t) slot];
    menu.addItem (kAssignNone, "Nothing", true, current == BoardStomps::kNone);
    menu.addSeparator();
    for (int code = 0; code < kTrackChainSize; ++code)
        menu.addItem (kAssignBase + code, BoardStomps::name (code), true, current == code);
    menu.addSeparator();
    for (int code = BoardStomps::kPedalBase; code < BoardStomps::kPresetBase; ++code)
        menu.addItem (kAssignBase + code, BoardStomps::name (code), true, current == code);
    menu.addSeparator();
    for (int code = BoardStomps::kPresetBase; code < BoardStomps::kSceneBase; ++code)
        menu.addItem (kAssignBase + code, BoardStomps::name (code), true, current == code);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&target), [this, slot] (int result)
    {
        if (result == kAssignNone)
            owner.assign (slot, BoardStomps::kNone);
        else if (result >= kAssignBase)
            owner.assign (slot, result - kAssignBase);
    });
}

void PedalboardEditor::showEffectPanel (int effectCode, juce::Component& target)
{
    if (effectCode < 0 || ! owner.pedalboard().readEffect (effectCode))
        return;
    auto panel = std::make_unique<EffectPanel> (owner.pedalboard(), effectCode);
    juce::CallOutBox::launchAsynchronously (std::move (panel), getLocalArea (&target, target.getLocalBounds()), this);
}

void PedalboardEditor::showPresetMenu()
{
    juce::PopupMenu menu;
    const auto& list = owner.presets();
    bool separated = false;
    for (int i = 0; i < (int) list.size(); ++i)
    {
        if (! separated && ! list[(size_t) i].factory)
        {
            menu.addSeparator();
            separated = true;
        }
        menu.addItem (i + 1, list[(size_t) i].name, true, i == owner.presetIndex());
    }
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&presetMenu), [this] (int result)
    {
        if (result > 0)
        {
            owner.recallPreset (result - 1);
            say ("Preset: " + owner.presetName());
        }
    });
}

void PedalboardEditor::showNamMenu()
{
    juce::PopupMenu menu;
    menu.addItem (1, "Choose a .nam capture...");
    menu.addItem (2, "Clear (the amp's built-in voicing)", owner.namFile() != juce::File());
    const auto models = NamLibrary::instance().list();
    if (! models.empty())
    {
        menu.addSeparator();
        menu.addSectionHeader ("In " + NamLibrary::instance().folder().getFullPathName());
        for (int i = 0; i < (int) models.size(); ++i)
            menu.addItem (10 + i, models[(size_t) i].name);
    }
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&namMenu), [this, models] (int result)
    {
        if (result == 1)
        {
            chooser = std::make_unique<juce::FileChooser> ("Choose your Neural Amp Modeler capture",
                                                          NamLibrary::instance().folder(), "*.nam");
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                  [this] (const juce::FileChooser& fc)
                                  {
                                      if (const auto file = fc.getResult(); file.existsAsFile())
                                      {
                                          owner.useNamFile (file);
                                          say ("NAM capture: " + file.getFileName());
                                      }
                                  });
        }
        else if (result == 2)
        {
            owner.useNamFile ({});
            say ("NAM capture cleared.");
        }
        else if (result >= 10 && result - 10 < (int) models.size())
        {
            const auto file = NamLibrary::instance().folder().getChildFile (models[(size_t) (result - 10)].name);
            if (file.existsAsFile())
            {
                owner.useNamFile (file);
                say ("NAM capture: " + file.getFileName());
            }
        }
    });
}

void PedalboardEditor::showMappingMenu()
{
    juce::PopupMenu menu;
    menu.addItem (1, "Use LoopMind's learned FBV mapping");
    menu.addItem (2, "Back to the built-in LoopMind profile", owner.hasLearnedMapping());
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&mappingMenu), [this] (int result)
    {
        if (result == 1)
        {
            juce::String error;
            say (owner.importAppMapping (error) ? "FBV mapping taken from LoopMind." : error);
        }
        else if (result == 2)
        {
            owner.resetMapping();
            say ("FBV mapping: the built-in LoopMind profile (CC 20-36 on channel 1).");
        }
    });
}

void PedalboardEditor::importPreset()
{
    chooser = std::make_unique<juce::FileChooser> ("Import a LoopMind preset", owner.presetFolder(), "*.json");
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [this] (const juce::FileChooser& fc)
                          {
                              const auto file = fc.getResult();
                              if (! file.existsAsFile())
                                  return;
                              juce::String error;
                              say (owner.importPreset (file, error) ? "Imported " + file.getFileNameWithoutExtension() : error);
                          });
}

void PedalboardEditor::exportPreset()
{
    auto* window = new juce::AlertWindow ("Export preset", "Saved in LoopMind's presets folder, so the app lists it too.",
                                          juce::MessageBoxIconType::NoIcon, this);
    window->addTextEditor ("name", owner.presetName(), "Name");
    window->addButton ("Save", 1, juce::KeyPress (juce::KeyPress::returnKey));
    window->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    window->enterModalState (true, juce::ModalCallbackFunction::create ([this, window] (int result)
    {
        if (result == 1)
        {
            juce::String error;
            juce::File written;
            const auto name = window->getTextEditorContents ("name");
            say (owner.exportPreset (name, error, &written) ? "Saved " + written.getFileName() + " in the presets folder." : error);
        }
    }), true);
}
} // namespace lm
