#include "InstrumentSlotView.h"
#include "InstrumentPanel.h"
#include "LoopMindLookAndFeel.h"

namespace lm
{
namespace
{
using Category = InstrumentTracks::PickerCategory;
constexpr int kNoneId = 1;          // menu ids: None, then 100 + preset, 100 + kPluginItemOffset + plugin
constexpr int kPresetBase = 100;

juce::String trackName (const ProjectInfo& project, int track)
{
    const auto& name = project.trackNames[(size_t) track];
    return name.isNotEmpty() ? name : "Track " + juce::String (track + 1);
}
} // namespace

InstrumentSlotView::InstrumentSlotView (Engine& e, ProjectInfo& p, Style s) : engine (e), project (p), style (s)
{
    heading.setFont (uiFont (style == Style::Keys ? Type::label : Type::body, true));
    heading.setInterceptsMouseClicks (false, false);
    addAndMakeVisible (heading);
    status.setFont (uiFont (Type::caption));
    status.setColour (juce::Label::textColourId, Palette::textQuiet);
    status.setInterceptsMouseClicks (false, false);
    addChildComponent (status);

    prev.setButtonText (juce::String::fromUTF8 ("\xe2\x97\x80"));
    next.setButtonText (juce::String::fromUTF8 ("\xe2\x96\xb6"));
    prev.setTooltip ("Previous instrument preset (a keyboard button can learn this: Action > Previous instrument preset)");
    next.setTooltip ("Next instrument preset (a keyboard button can learn this: Action > Next instrument preset)");
    prev.onClick = [this]
    {
        if (InstrumentTracks::stepPreset (engine, project, track, -1) >= 0 && onEdited) onEdited();
        refresh();
    };
    next.onClick = [this]
    {
        if (InstrumentTracks::stepPreset (engine, project, track, 1) >= 0 && onEdited) onEdited();
        refresh();
    };

    power.setClickingTogglesState (true);
    power.setColour (juce::TextButton::buttonOnColourId, Palette::playing.darker (0.35f));
    power.setTooltip ("Instrument on / off (off: the track stays an instrument track, silent)");
    power.onClick = [this]
    {
        InstrumentTracks::setSlotOn (engine, track, power.getToggleState());
        if (onEdited) onEdited();
    };
    edit.setTooltip ("A plugin instrument: its own editor. A built-in one: its panel (which keyboard plays it)");
    edit.onClick = [this]
    {
        auto* instrument = engine.getTrackInstrument (track);
        if (instrument == nullptr)
            return;
        if (instrument->isPlugin())
        {
            if (InstrumentUi::openPluginEditor) InstrumentUi::openPluginEditor (track);
            return;
        }
        const juce::Component::SafePointer<InstrumentSlotView> safe (this);
        InstrumentPanel::show (engine, project, track, edit, [safe] { if (safe != nullptr && safe->onEdited) safe->onEdited(); });
    };
    for (auto* b : { &prev, &next, &power, &edit })
        b->setComponentID ("compact-control");
    for (auto* c : std::initializer_list<juce::Component*> { &prev, &next, &power, &edit })
        addAndMakeVisible (c);

    sound.setTooltip ("This track's instrument: None records its audio input; a sound makes it an instrument "
                      "track played from your MIDI keyboard");
    sound.onChange = [this]
    {
        const auto id = sound.getSelectedId();
        if (id == kNoneId) pick (InstrumentTracks::kNoInstrument);
        else if (id >= kPresetBase) pick (id - kPresetBase);
    };
    addAndMakeVisible (sound);
    if (style == Style::Keys)
    {
        for (int c = 0; c < InstrumentTracks::kPickerCategories; ++c)
        {
            auto& tab = tabs[(size_t) c];
            tab.setButtonText (InstrumentTracks::pickerCategoryName ((Category) c));
            tab.setClickingTogglesState (false);
            tab.setColour (juce::TextButton::buttonOnColourId, Palette::accent.darker (0.35f));
            tab.setConnectedEdges ((c > 0 ? juce::Button::ConnectedOnLeft : 0)
                                   | (c + 1 < InstrumentTracks::kPickerCategories ? juce::Button::ConnectedOnRight : 0));
            tab.onClick = [this, c] { categoryChosen = true; showCategory ((Category) c); };
            addAndMakeVisible (tab);
        }
        none.setTooltip ("No instrument: the track records its audio input again");
        none.setColour (juce::TextButton::buttonOnColourId, Palette::stopped.darker (0.3f));
        none.onClick = [this] { pick (InstrumentTracks::kNoInstrument); };
        addAndMakeVisible (none);
        newTrack.setTooltip ("Add a track playing the last instrument chosen, and select it");
        newTrack.onClick = [this]
        {
            const auto preset = InstrumentUi::lastPreset ? InstrumentUi::lastPreset() : InstrumentPresets::defaultIndex();
            int created = -1;
            juce::String error;
            if (! InstrumentTracks::addInstrumentTrack (engine, project, preset, created, error))
            {
                if (InstrumentUi::showMessage) InstrumentUi::showMessage (error);
                return;
            }
            if (InstrumentUi::showMessage)
                InstrumentUi::showMessage ("Track " + juce::String (created + 1) + " plays " + InstrumentPresets::get (preset).name
                                           + " - arm it and play the keyboard");
            track = created;
            if (onEdited) onEdited();
            refresh();
        };
        addAndMakeVisible (newTrack);
    }

    for (int i = 0; i < kInstrumentMacros; ++i)
    {
        auto& knob = knobs[(size_t) i];
        knob.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
        knob.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        knob.setRange (0.0, 1.0);
        knob.setPopupDisplayEnabled (true, false, nullptr);
        knob.onValueChange = [this, i]
        {
            if (auto* instrument = engine.getTrackInstrument (track))
                instrument->setMacro (i, (float) knobs[(size_t) i].getValue());
            if (onEdited) onEdited();
        };
        addChildComponent (knob);
        auto& name = knobNames[(size_t) i];
        name.setJustificationType (juce::Justification::centred);
        name.setFont (uiFont (Type::caption));
        name.setColour (juce::Label::textColourId, Palette::textDim);
        name.setInterceptsMouseClicks (false, false);
        addChildComponent (name);
    }

    for (auto* c : getChildren())
        c->setWantsKeyboardFocus (false);
    rebuildMenu();
    if (style == Style::Keys)
        track = InstrumentTracks::keysTrack (engine);
    refresh();
}

InstrumentSlotView::~InstrumentSlotView() = default;

bool InstrumentSlotView::choose (Engine& engine, ProjectInfo& project, int track, int choice)
{
    if (track < 0 || track >= kMaxTracks)
        return false;
    if (choice >= InstrumentUi::kPluginItemOffset)
    {
        // a plugin instrument (src/plugins) in the same slot
        if (! InstrumentUi::choosePlugin || ! InstrumentUi::choosePlugin (engine, project, track, choice - InstrumentUi::kPluginItemOffset))
            return false;
        InstrumentTracks::setSlotOn (engine, track, true);
        return true;
    }
    const auto changed = InstrumentTracks::chooseSlot (engine, project, track, choice);
    if (changed && choice >= 0 && InstrumentUi::presetChosen)
        InstrumentUi::presetChosen (choice);
    return changed;
}

void InstrumentSlotView::pick (int choice)
{
    if (choose (engine, project, track, choice) && onEdited)
        onEdited();
    categoryChosen = false;
    shownPreset = -2;
    refresh();
}

void InstrumentSlotView::setTrack (int t)
{
    t = juce::jlimit (0, kMaxTracks - 1, t);
    if (t == track)
        return;
    track = t;
    shownPreset = -2;
    categoryChosen = false;
    refresh();
}

bool InstrumentSlotView::hasInstrument() const
{
    return engine.getTrackInstrument (track) != nullptr;
}

void InstrumentSlotView::rebuildMenu()
{
    pluginNames = InstrumentUi::pluginInstruments ? InstrumentUi::pluginInstruments() : juce::StringArray();
    sound.clear (juce::dontSendNotification);
    sound.addItem ("None (audio input)", kNoneId);
    for (int c = 0; c < (int) Category::Plugins; ++c)
    {
        sound.addSectionHeading (InstrumentTracks::pickerCategoryName ((Category) c));
        for (auto preset : InstrumentTracks::presetsIn ((Category) c))
            sound.addItem (InstrumentPresets::get (preset).name, kPresetBase + preset);
    }
    if (! pluginNames.isEmpty())
        sound.addSectionHeading (InstrumentTracks::pickerCategoryName (Category::Plugins));
    for (int i = 0; i < pluginNames.size(); ++i)
        sound.addItem (pluginNames[i], kPresetBase + InstrumentUi::kPluginItemOffset + i);
    shownPreset = -2;
}

void InstrumentSlotView::showCategory (Category c)
{
    category = c;
    for (int i = 0; i < InstrumentTracks::kPickerCategories; ++i)
        tabs[(size_t) i].setToggleState (i == (int) c, juce::dontSendNotification);
    rebuildSoundButtons();
    resized();
    repaint();
    if (onHeightChanged) onHeightChanged();   // another number of sounds
}

void InstrumentSlotView::rebuildSoundButtons()
{
    sounds.clear();
    soundChoices.clear();
    if (category == Category::Plugins)
        for (int i = 0; i < pluginNames.size(); ++i)
            soundChoices.push_back (InstrumentUi::kPluginItemOffset + i);
    else
        soundChoices = InstrumentTracks::presetsIn (category);
    for (auto choice : soundChoices)
    {
        auto button = std::make_unique<juce::TextButton> (choice >= InstrumentUi::kPluginItemOffset
                                                              ? pluginNames[choice - InstrumentUi::kPluginItemOffset]
                                                              : juce::String (InstrumentPresets::get (choice).name));
        button->setColour (juce::TextButton::buttonOnColourId, Palette::track (track).darker (0.25f));
        button->setWantsKeyboardFocus (false);
        button->onClick = [this, choice] { pick (choice); };
        addAndMakeVisible (*button);
        sounds.push_back (std::move (button));
    }
    status.setText (category == Category::Plugins && pluginNames.isEmpty()
                        ? juce::String ("No plugin instruments yet: Plugins... (top bar) scans your VST3 / AU folders")
                        : juce::String(),
                    juce::dontSendNotification);
    status.setVisible (status.getText().isNotEmpty());
    shownPreset = -2;
}

void InstrumentSlotView::refresh()
{
    if (style == Style::Keys)
    {
        const auto keys = InstrumentTracks::keysTrack (engine);
        if (keys != track)
        {
            track = keys;
            shownPreset = -2;
            categoryChosen = false;
        }
    }
    auto* instrument = engine.getTrackInstrument (track);
    const auto preset = instrument == nullptr ? -1 : instrument->isPlugin() ? InstrumentUi::kPluginItemOffset : instrument->getPresetIndex();
    const auto name = instrument == nullptr ? juce::String() : juce::String::fromUTF8 (instrument->displayName());

    const auto label = style == Style::Keys
                           ? "Instrument  -  " + trackName (project, track) + (instrument != nullptr ? ":  " + name : juce::String (":  none (audio input)"))
                           : juce::String ("Instrument");
    if (heading.getText() != label)
        heading.setText (label, juce::dontSendNotification);
    heading.setColour (juce::Label::textColourId, instrument != nullptr ? Palette::track (track) : Palette::textDim);

    const bool on = InstrumentTracks::isSlotOn (engine, track);
    power.setToggleState (instrument != nullptr && on, juce::dontSendNotification);
    power.setButtonText (on ? "On" : "Off");
    for (auto* b : { &power, &edit })
        b->setEnabled (instrument != nullptr);
    const bool stepping = instrument != nullptr && ! instrument->isPlugin();
    prev.setEnabled (stepping);
    next.setEnabled (stepping);
    edit.setButtonText (instrument != nullptr && instrument->isPlugin() ? "Editor" : "Edit");

    if (preset != shownPreset || name != shownName)
    {
        shownPreset = preset;
        shownName = name;
        if (instrument == nullptr)
            sound.setSelectedId (kNoneId, juce::dontSendNotification);
        else if (instrument->isPlugin())
            sound.setText (name, juce::dontSendNotification);
        else
            sound.setSelectedId (kPresetBase + preset, juce::dontSendNotification);
        if (style == Style::Keys)
        {
            const auto wanted = instrument == nullptr ? category
                              : instrument->isPlugin() ? Category::Plugins
                                                       : InstrumentTracks::pickerCategory (preset);
            if (! categoryChosen && (wanted != category || sounds.empty()))
                showCategory (wanted);
            for (size_t i = 0; i < sounds.size(); ++i)
            {
                const auto choice = soundChoices[i];
                const bool current = instrument != nullptr
                                     && (instrument->isPlugin() ? sounds[i]->getButtonText() == name
                                                                : choice == preset);
                sounds[i]->setToggleState (current, juce::dontSendNotification);
                sounds[i]->setColour (juce::TextButton::buttonOnColourId, Palette::track (track).darker (0.25f));
            }
            none.setToggleState (instrument == nullptr, juce::dontSendNotification);
        }
        for (int i = 0; i < kInstrumentMacros; ++i)
        {
            const auto macro = instrument != nullptr ? juce::String::fromUTF8 (instrument->macroName (i)) : juce::String();
            const bool used = macro.isNotEmpty() && macro != "-";
            knobNames[(size_t) i].setText (used ? macro : juce::String(), juce::dontSendNotification);
            knobs[(size_t) i].setVisible (used);
            knobNames[(size_t) i].setVisible (used);
            knobs[(size_t) i].setColour (juce::Slider::rotarySliderFillColourId, Palette::track (track));
        }
        if (shownHasInstrument != (instrument != nullptr))
        {
            shownHasInstrument = instrument != nullptr;
            if (onHeightChanged) onHeightChanged();
        }
        resized();
        repaint();
    }
    if (instrument != nullptr)
        for (int i = 0; i < kInstrumentMacros; ++i)
            if (! knobs[(size_t) i].isMouseButtonDown())
                knobs[(size_t) i].setValue (instrument->getMacro (i), juce::dontSendNotification);
}

void InstrumentSlotView::timerCallback()
{
    if (++refreshTicks >= 30)
    {
        refreshTicks = 0;
        // plugin instruments come and go with scans
        const auto names = InstrumentUi::pluginInstruments ? InstrumentUi::pluginInstruments() : juce::StringArray();
        if (names != pluginNames)
        {
            rebuildMenu();
            if (style == Style::Keys)
                rebuildSoundButtons();
        }
    }
    refresh();
}

void InstrumentSlotView::visibilityChanged()
{
    if (isShowing())
    {
        refresh();
        startTimerHz (10);
    }
    else
        stopTimer();
}

int InstrumentSlotView::knobsHeight() const
{
    return hasInstrument() ? 58 : 0;
}

namespace
{
constexpr int kKeysRow = 28, kSoundRow = 30, kSoundWidth = 140;
int knobColumnWidth (int width) { return juce::jlimit (220, 330, width * 3 / 10); }
bool knobsBesideAt (int width) { return width >= 760; }
} // namespace

int InstrumentSlotView::preferredHeight (int width) const
{
    if (style == Style::Mixer)
        return 12 + 26 + 4 + 28 + (hasInstrument() ? 6 + knobsHeight() : 0) + 8;
    // Keys: heading row, tabs, the sound buttons (wrapping); the knobs beside them when wide
    const bool beside = knobsBesideAt (width);
    const auto soundsWidth = juce::jmax (kSoundWidth, width - 20 - (beside ? knobColumnWidth (width) + 10 : 0));
    const auto perRow = juce::jmax (1, soundsWidth / kSoundWidth);
    const auto count = juce::jmax (1, (int) soundChoices.size());
    const auto rows = (count + perRow - 1) / perRow;
    auto h = 6 + kKeysRow + 4 + kKeysRow + 4 + rows * kSoundRow + 6;
    if (hasInstrument())
        h = beside ? juce::jmax (h, 6 + kKeysRow + 4 + knobsHeight() + 6) : h + knobsHeight() + 4;
    return h;
}

void InstrumentSlotView::paint (juce::Graphics& g)
{
    const auto r = getLocalBounds().toFloat().reduced (0.5f);
    g.setColour (Palette::panelLight);
    g.fillRoundedRectangle (r, 7.0f);
    g.setColour (hasInstrument() ? Palette::track (track).withAlpha (0.55f) : Palette::line);
    g.drawRoundedRectangle (r, 7.0f, 1.0f);
}

void InstrumentSlotView::resized()
{
    auto r = getLocalBounds().reduced (10, 6);
    const auto placeKnobs = [this] (juce::Rectangle<int> area)
    {
        knobArea = area;
        auto names = area.removeFromBottom (16);
        const auto w = area.getWidth() / kInstrumentMacros;
        for (int i = 0; i < kInstrumentMacros; ++i)
        {
            knobs[(size_t) i].setBounds (area.removeFromLeft (w).reduced (4, 0));
            knobNames[(size_t) i].setBounds (names.removeFromLeft (w));
        }
    };

    if (style == Style::Mixer)
    {
        auto top = r.removeFromTop (26);
        edit.setBounds (top.removeFromRight (54).reduced (1, 1));
        power.setBounds (top.removeFromRight (48).reduced (1, 1));
        heading.setBounds (top);
        r.removeFromTop (4);
        auto row = r.removeFromTop (28);
        next.setBounds (row.removeFromRight (30).reduced (1, 1));
        prev.setBounds (row.removeFromRight (30).reduced (1, 1));
        row.removeFromRight (4);
        sound.setBounds (row.reduced (0, 1));
        if (hasInstrument())
        {
            r.removeFromTop (6);
            placeKnobs (r.removeFromTop (knobsHeight()));
        }
        return;
    }

    // Keys
    auto top = r.removeFromTop (kKeysRow);
    const auto compact = getHeight() < preferredHeight (getWidth());
    sound.setVisible (compact);
    heading.setVisible (! compact);
    none.setVisible (! compact);
    for (auto& tab : tabs) tab.setVisible (! compact);
    for (auto& button : sounds) button->setVisible (! compact);
    status.setVisible (! compact && status.getText().isNotEmpty());
    newTrack.setButtonText (compact ? "+ Track" : "New instrument track");
    if (compact)
    {
        newTrack.setBounds (top.removeFromRight (80).reduced (2, 0));
        edit.setBounds (top.removeFromRight (62).reduced (2, 0));
        power.setBounds (top.removeFromRight (48).reduced (2, 0));
        next.setBounds (top.removeFromRight (34).reduced (2, 0));
        prev.setBounds (top.removeFromRight (34).reduced (2, 0));
        sound.setBounds (top.reduced (2, 0));
        if (hasInstrument())
            placeKnobs (r.withTrimmedTop (4));
        return;
    }
    newTrack.setBounds (top.removeFromRight (juce::jlimit (110, 180, top.getWidth() / 5)).reduced (2, 0));
    top.removeFromRight (6);
    edit.setBounds (top.removeFromRight (60).reduced (2, 0));
    power.setBounds (top.removeFromRight (52).reduced (2, 0));
    next.setBounds (top.removeFromRight (36).reduced (2, 0));
    prev.setBounds (top.removeFromRight (36).reduced (2, 0));
    heading.setBounds (top);
    r.removeFromTop (4);

    if (knobsBesideAt (getWidth()))
    {
        auto column = r.removeFromRight (knobColumnWidth (getWidth()));
        r.removeFromRight (10);
        if (hasInstrument())
            placeKnobs (column.withSizeKeepingCentre (column.getWidth(), juce::jmin (column.getHeight(), knobsHeight())));
    }
    else if (hasInstrument())
    {
        placeKnobs (r.removeFromBottom (knobsHeight()));
        r.removeFromBottom (4);
    }
    auto tabRow = r.removeFromTop (kKeysRow);
    none.setBounds (tabRow.removeFromRight (juce::jmin (80, tabRow.getWidth() / 7)).reduced (2, 0));
    tabRow.removeFromRight (6);
    const auto tabW = tabRow.getWidth() / InstrumentTracks::kPickerCategories;
    for (auto& tab : tabs)
        tab.setBounds (tabRow.removeFromLeft (tabW));
    r.removeFromTop (4);

    soundsArea = r;
    status.setBounds (r.withHeight (kSoundRow));
    const auto perRow = juce::jmax (1, soundsArea.getWidth() / kSoundWidth);
    const auto w = soundsArea.getWidth() / perRow;
    for (size_t i = 0; i < sounds.size(); ++i)
    {
        const auto col = (int) i % perRow, row = (int) i / perRow;
        sounds[i]->setBounds (juce::Rectangle<int> (soundsArea.getX() + col * w, soundsArea.getY() + row * kSoundRow, w, kSoundRow)
                                  .reduced (2, 2));
    }
}
} // namespace lm
