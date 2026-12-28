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
    heading.setFont (uiFont (Type::body, true));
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
    addChildComponent (sound);
    sound.setVisible (style == Style::Mixer);   // (the Keys look has a button per sound)
    if (style == Style::Keys)
    {
        heading.setInterceptsMouseClicks (true, false);   // its tooltip: a long name whole
        owner.setFont (uiFont (Type::caption));
        owner.setColour (juce::Label::textColourId, Palette::textDim);
        owner.setInterceptsMouseClicks (false, false);
        addAndMakeVisible (owner);
        status.setJustificationType (juce::Justification::topLeft);
        categoryMenu.setTitle ("Sound category");
        categoryMenu.setTooltip ("Choose the kind of sound, or None: the track records its audio input again");
        categoryMenu.setColour (juce::TextButton::buttonOnColourId, Palette::accent.darker (0.35f));
        categoryMenu.setToggleState (true, juce::dontSendNotification);
        categoryMenu.onClick = [this] { showCategoryMenu(); };
        addAndMakeVisible (categoryMenu);
        more.setTooltip ("The rest of the sounds in this category");
        more.onClick = [this] { showMoreSounds(); };
        addChildComponent (more);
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
    categoryMenu.setButtonText (InstrumentTracks::pickerCategoryName (c));
    rebuildSoundButtons();
    resized();
}

void InstrumentSlotView::showCategoryMenu()
{
    constexpr int kFirstCategory = 1, kNone = 100;
    juce::PopupMenu menu;
    for (int c = 0; c < InstrumentTracks::kPickerCategories; ++c)
        menu.addItem (kFirstCategory + c, InstrumentTracks::pickerCategoryName ((Category) c), true, c == (int) category);
    menu.addSeparator();
    menu.addItem (kNone, "None (audio input)", true, ! hasInstrument());
    const juce::Component::SafePointer<InstrumentSlotView> safe (this);
    const auto target = track;
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&categoryMenu).withMinimumWidth (categoryMenu.getWidth()),
                        [safe, target] (int result)
    {
        if (safe == nullptr || result <= 0)
            return;
        if (result == kNone)
        {
            if (safe->track == target)   // the keys may have moved to another track meanwhile
                safe->pick (InstrumentTracks::kNoInstrument);
            return;
        }
        safe->categoryChosen = true;
        safe->showCategory ((Category) (result - kFirstCategory));
        safe->refresh();
    });
}

void InstrumentSlotView::showMoreSounds()
{
    juce::PopupMenu menu;
    std::vector<int> choices;
    for (auto i = shownSounds; i < sounds.size(); ++i)
    {
        choices.push_back (soundChoices[i]);
        menu.addItem ((int) choices.size(), sounds[i]->getButtonText(), true, sounds[i]->getToggleState());
    }
    const juce::Component::SafePointer<InstrumentSlotView> safe (this);
    const auto target = track;
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&more), [safe, target, choices] (int result)
    {
        if (safe != nullptr && result > 0 && safe->track == target)
            safe->pick (choices[(size_t) result - 1]);
    });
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
        addChildComponent (*button);   // resized() shows those with room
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
                           ? (instrument != nullptr ? name : juce::String ("None (audio input)"))
                           : juce::String ("Instrument");
    if (style == Style::Keys)
        if (const auto text = trackName (project, track); owner.getText() != text)
            owner.setText (text, juce::dontSendNotification);
    if (heading.getText() != label)
    {
        heading.setText (label, juce::dontSendNotification);
        heading.setTooltip (style == Style::Keys ? label : juce::String());
    }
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
            {
                rebuildSoundButtons();
                resized();
            }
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

int InstrumentSlotView::preferredHeight() const
{
    return 12 + 26 + 4 + 28 + (hasInstrument() ? 6 + knobsHeight() : 0) + 8;
}

void InstrumentSlotView::setSides (int left, int right)
{
    if (left == leftSide && right == rightSide)
        return;
    leftSide = left;
    rightSide = right;
    resized();
    repaint();
}

bool InstrumentSlotView::hitTest (int x, int y)
{
    return style == Style::Mixer || ! middle.contains (x, y);   // the keyboard's own
}

void InstrumentSlotView::paint (juce::Graphics& g)
{
    const auto panel = [&g, this] (juce::Rectangle<int> area)
    {
        if (area.isEmpty())
            return;
        const auto r = area.toFloat().reduced (0.5f);
        g.setColour (Palette::panelLight);
        g.fillRoundedRectangle (r, 7.0f);
        g.setColour (hasInstrument() ? Palette::track (track).withAlpha (0.55f) : Palette::line);
        g.drawRoundedRectangle (r, 7.0f, 1.0f);
    };
    if (style == Style::Mixer)
        return panel (getLocalBounds());
    panel (getLocalBounds().withWidth (leftSide));
    panel (getLocalBounds().withLeft (getWidth() - rightSide));
}

void InstrumentSlotView::layoutKnob (int index, juce::Rectangle<int> cell)
{
    knobNames[(size_t) index].setBounds (cell.removeFromBottom (16));
    knobs[(size_t) index].setBounds (cell.reduced (4, 0));
}

void InstrumentSlotView::resized()
{
    if (style == Style::Keys)
        return layoutKeys();
    auto r = getLocalBounds().reduced (10, 6);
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
        auto area = r.removeFromTop (knobsHeight());
        const auto w = area.getWidth() / kInstrumentMacros;
        for (int i = 0; i < kInstrumentMacros; ++i)
            layoutKnob (i, area.removeFromLeft (w));
    }
}

void InstrumentSlotView::layoutKeys()
{
    constexpr int kSmallestRow = 26, kTallestRow = 36, kTallestKnob = 92, kSmallestCell = 52, kAboveKnobs = 22 + 4 + 28 + 6, kOwner = 16;
    auto r = getLocalBounds();
    const auto left = r.removeFromLeft (leftSide), right = r.removeFromRight (rightSide);
    middle = r.withTrimmedLeft (leftSide > 0 ? kKeyboardGap : 0).withTrimmedRight (rightSide > 0 ? kKeyboardGap : 0);

    // left: the category, then its sounds; those without room are under More...
    auto list = left.reduced (10, 8);
    categoryMenu.setBounds (list.removeFromTop (32));
    list.removeFromTop (6);
    status.setBounds (list);
    const auto fits = (size_t) juce::jmax (0, list.getHeight() / kSmallestRow);
    const bool overflow = sounds.size() > fits;
    shownSounds = overflow ? (fits > 0 ? fits - 1 : 0) : sounds.size();
    const auto rows = juce::jmax (1, (int) shownSounds + (overflow ? 1 : 0));
    const auto rowHeight = juce::jlimit (kSmallestRow, kTallestRow, list.getHeight() / rows);
    bool currentHidden = false;
    for (size_t i = 0; i < sounds.size(); ++i)
    {
        const bool shown = i < shownSounds;
        sounds[i]->setVisible (shown);
        if (shown)
            sounds[i]->setBounds (list.removeFromTop (rowHeight).reduced (0, 1));
        else
            currentHidden = currentHidden || sounds[i]->getToggleState();
    }
    more.setVisible (overflow);
    more.setColour (juce::TextButton::buttonOnColourId, Palette::track (track).darker (0.25f));
    more.setToggleState (currentHidden, juce::dontSendNotification);
    if (overflow)
        more.setBounds (list.removeFromTop (rowHeight).reduced (0, 1));

    // right: whose sound it is, the slot's buttons, the knobs in pairs with + instrument track after the last
    // (on a screen too low for that: in threes, without the track's name)
    auto slot = right.reduced (10, 8);
    const bool low = slot.getHeight() - kOwner - kAboveKnobs < 3 * kSmallestCell;
    const int columns = low ? 3 : 2, knobRows = low ? 2 : 3;
    owner.setVisible (! low);
    if (! low)
        owner.setBounds (slot.removeFromTop (kOwner));
    heading.setBounds (slot.removeFromTop (22));
    slot.removeFromTop (4);
    auto buttons = slot.removeFromTop (28);
    const auto step = buttons.getWidth() / 5;
    prev.setBounds (buttons.removeFromLeft (step).reduced (1, 1));
    next.setBounds (buttons.removeFromLeft (step).reduced (1, 1));
    power.setBounds (buttons.removeFromLeft (buttons.getWidth() * 45 / 100).reduced (1, 1));
    edit.setBounds (buttons.reduced (1, 1));
    slot.removeFromTop (6);
    const auto cellWidth = slot.getWidth() / columns, cellHeight = juce::jmin (kTallestKnob, slot.getHeight() / knobRows);
    const auto cell = [&] (int i)
    {
        return juce::Rectangle<int> (slot.getX() + (i % columns) * cellWidth, slot.getY() + (i / columns) * cellHeight, cellWidth, cellHeight);
    };
    for (int i = 0; i < kInstrumentMacros; ++i)
        layoutKnob (i, cell (i));
    newTrack.setBounds (cell (kInstrumentMacros).withSizeKeepingCentre (juce::jmin (64, cellWidth), juce::jmin (28, cellHeight)));
}

juce::String InstrumentSlotView::layoutProblem()
{
    juce::StringArray problems;
    const auto was = category;
    const auto check = [&] (const juce::Component& c, const juce::String& name, juce::Point<int> smallest)
    {
        if (c.isVisible() && (! getLocalBounds().contains (c.getBounds()) || c.getBounds().intersects (middle)
                              || c.getWidth() < smallest.x || c.getHeight() < smallest.y))
            problems.add (name + " at " + c.getBounds().toString());
    };
    for (int c = 0; c < (int) Category::Plugins; ++c)
    {
        showCategory ((Category) c);
        if (more.isVisible())
            problems.add (juce::String (InstrumentTracks::pickerCategoryName (category)) + ": not every sound has a button");
        for (const auto& s : sounds)
            check (*s, s->getButtonText(), { 120, 24 });
    }
    showCategory (was);
    refresh();
    check (categoryMenu, "category", { 120, 28 });
    check (heading, "sound name", { 120, 20 });
    if (! owner.isVisible())
        problems.add ("the track's name has no room");
    for (auto* b : { &prev, &next, &power, &edit })
        check (*b, b->getButtonText(), { 24, 24 });
    check (newTrack, "+ instrument track", { 48, 24 });
    for (const auto& k : knobs)
        check (k, "knob", { 36, 36 });
    return problems.joinIntoString ("; ");
}
} // namespace lm
