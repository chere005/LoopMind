#include "InstrumentSlotView.h"
#include "InstrumentPanel.h"
#include "LoopMindLookAndFeel.h"

#include <algorithm>
#include <cmath>

namespace lm
{
namespace
{
using Category = InstrumentTracks::PickerCategory;
constexpr int kNoneId = 1;          // menu ids: None, then 100 + preset, 100 + kPluginItemOffset + plugin
constexpr int kPresetBase = 100;
static_assert (VocoderKnob::Count == kInstrumentMacros && InstrumentTracks::kVocoderChoice < InstrumentUi::kPluginItemOffset);

juce::String trackName (const ProjectInfo& project, int track)
{
    const auto& name = project.trackNames[(size_t) track];
    return name.isNotEmpty() ? name : "Track " + juce::String (track + 1);
}

// the Keys look's sections and sounds
constexpr int kLowestRow = 18, kTallestRow = 34, kColumns = 4;

/** What a button of this height needs for its text (squeezed no more than any fitted text), its margins and the gap to the next. */
int widthFor (const juce::String& text, int height)
{
    const auto font = uiFont (juce::jlimit (Type::caption, Type::small, (float) height * 0.58f), true);   // (LookAndFeel: compact-control)
    return (int) std::ceil (juce::GlyphArrangement::getStringWidth (font, text) * Type::minimumScale) + 20;
}

const char* groupButtonName (Category c)
{
    return c == Category::MoogStyle ? "Moog" : c == Category::PadsDrums ? "Pads" : InstrumentTracks::pickerCategoryName (c);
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
        if (hasVocoder())
        {
            project.resetVocals (engine, track);
            if (onEdited) onEdited();
            return refresh();
        }
        InstrumentTracks::setSlotOn (engine, track, power.getToggleState());
        if (onEdited) onEdited();
    };
    edit.setTooltip ("A plugin instrument: its own editor. A built-in one: its panel (which keyboard plays it)");
    edit.onClick = [this]
    {
        if (hasVocoder() && onEditVocals)
            return onEditVocals (track);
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
        for (int c = 0; c < InstrumentTracks::kPickerCategories; ++c)
        {
            const auto group = (Category) c;
            auto& button = groupButtons[(size_t) c];
            button.setButtonText (groupButtonName (group));
            button.setTitle (InstrumentTracks::pickerCategoryName (group));
            button.setTooltip (group == Category::Plugins ? juce::String ("Your VST3 / AU instruments")
                                                          : juce::String (InstrumentTracks::pickerCategoryName (group)));
            button.setComponentID ("compact-control");
            button.setColour (juce::TextButton::buttonOnColourId, Palette::accent.darker (0.35f));
            button.onClick = [this, group]
            {
                categoryChosen = true;
                category = group;
                resized();
            };
            addChildComponent (button);
        }
        none.setTooltip ("None: the track records its audio input again");
        none.setComponentID ("compact-control");
        none.onClick = [this] { pick (InstrumentTracks::kNoInstrument); };
        addAndMakeVisible (none);
        more.setTooltip ("The rest of these sounds");
        more.setComponentID ("compact-control");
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
            shownPreset = -2;
            categoryChosen = false;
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
        knob.onValueChange = [this, i] { turnKnob (i); };
        addChildComponent (knob);
        auto& name = knobNames[(size_t) i];
        name.setJustificationType (juce::Justification::centred);
        name.setFont (uiFont (Type::caption));
        name.setColour (juce::Label::textColourId, Palette::textDim);
        name.setInterceptsMouseClicks (false, false);
        addChildComponent (name);
    }
    pan.onChange = [this] (float value)
    {
        engine.setPlayPan (track, value);
        if (onEdited) onEdited();
    };
    addChildComponent (pan);

    for (auto* c : getChildren())
        c->setWantsKeyboardFocus (false);
    rebuildMenu();
    if (style == Style::Keys)
    {
        track = InstrumentTracks::keysTrack (engine);
        rebuildSoundButtons();
    }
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
    if (choice >= InstrumentTracks::kVocoderChoice)
    {
        if (! InstrumentTracks::chooseVocoder (engine, project, track, choice))
            return false;
        if (InstrumentUi::showMessage)
            InstrumentUi::showMessage (juce::String (InstrumentTracks::soundName (choice)) + " on " + trackName (project, track)
                                       + ": sing into its microphone and play the keys"
                                       + (engine.trackParams (track).monitor.load() ? juce::String() : juce::String (" (MON on to hear it)")));
        return true;
    }
    const auto changed = InstrumentTracks::chooseSlot (engine, project, track, choice);
    if (changed && choice >= 0 && InstrumentUi::presetChosen)
        InstrumentUi::presetChosen (choice);
    return changed;
}

void InstrumentSlotView::pick (int choice)
{
    const bool plugin = choice >= InstrumentUi::kPluginItemOffset;
    if (plugin)
    {
        // a scan since this list was made may have moved the plugins
        const auto now = InstrumentUi::pluginInstruments ? InstrumentUi::pluginInstruments() : juce::StringArray();
        if (now != pluginNames)
            choice = now.indexOf (pluginNames[choice - InstrumentUi::kPluginItemOffset]);
        if (choice < 0)
        {
            if (InstrumentUi::showMessage) InstrumentUi::showMessage ("That plugin instrument is no longer in the list");
            shownPreset = -2;
            return refresh();
        }
        if (now != pluginNames)
            choice += InstrumentUi::kPluginItemOffset;
    }
    const bool stayOpen = plugin && categoryChosen;   // the plugin list, to try the next
    bool changed = choose (engine, project, track, choice);
    if (choice == InstrumentTracks::kNoInstrument && hasVocoder() && ! InstrumentTracks::takeRunning (engine, track))
    {
        project.takeLiveVocals (engine);
        project.setVocalFx (engine, track, false);   // None is the audio input alone
        changed = true;
    }
    if (changed && hasVocoder() && engine.transport().selectedTrack.load() != track)
    {
        Command c;   // the keys play the selected track's Vocoder
        c.type = Command::Type::Select;
        c.track = track;
        c.scene = engine.transport().selectedScene.load();
        engine.post (c);
    }
    if (changed && onEdited)
        onEdited();
    categoryChosen = stayOpen;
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

void InstrumentSlotView::turnKnob (int index)
{
    const auto value = (float) knobs[(size_t) index].getValue();
    if (auto* instrument = engine.getTrackInstrument (track))
        instrument->setMacro (index, value);
    else if (hasVocoder())
    {
        engine.getVocalChain (track)->setVocoderKnob (index, value);
        project.takeLiveVocals (engine);
    }
    if (onEdited) onEdited();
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
        const bool vocoders = (Category) c == Category::Vocoder;
        sound.addSectionHeading (vocoders ? "Vocoder (sing and play)" : InstrumentTracks::pickerCategoryName ((Category) c));
        for (auto preset : InstrumentTracks::presetsIn ((Category) c))
            sound.addItem (InstrumentPresets::get (preset).name, kPresetBase + preset);
        if (vocoders)
            for (const auto choice : InstrumentTracks::vocoderChoices())
                sound.addItem (InstrumentTracks::soundName (choice), kPresetBase + choice);
    }
    if (! pluginNames.isEmpty())
        sound.addSectionHeading (InstrumentTracks::pickerCategoryName (Category::Plugins));
    for (int i = 0; i < pluginNames.size(); ++i)
        sound.addItem (pluginNames[i], kPresetBase + InstrumentUi::kPluginItemOffset + i);
    shownPreset = -2;
}

void InstrumentSlotView::showMoreSounds()
{
    juce::PopupMenu menu;
    std::vector<int> choices;
    for (auto i : hiddenSounds)
    {
        choices.push_back (sounds[i].choice);
        menu.addItem ((int) choices.size(), sounds[i].button->getTitle(), true, sounds[i].button->getToggleState());
    }
    const juce::Component::SafePointer<InstrumentSlotView> safe (this);
    const auto target = track;
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&more), [safe, target, choices, names = pluginNames] (int result)
    {
        if (safe != nullptr && result > 0 && safe->track == target && safe->pluginNames == names)
            safe->pick (choices[(size_t) result - 1]);
    });
}

void InstrumentSlotView::rebuildSoundButtons()
{
    sounds.clear();
    hiddenSounds.clear();
    const auto add = [this] (int choice, Category group, const juce::String& text, const juce::String& name)
    {
        auto button = std::make_unique<juce::TextButton> (text);
        button->setTitle (name);
        button->setTooltip (name);
        button->setComponentID ("compact-control");
        button->setColour (juce::TextButton::buttonOnColourId, Palette::track (track).darker (0.25f));
        button->setWantsKeyboardFocus (false);
        button->onClick = [this, choice] { pick (choice); };
        addChildComponent (*button);   // resized() shows those with room
        sounds.push_back ({ choice, group, std::move (button) });
    };
    for (int c = 0; c < (int) Category::Plugins; ++c)
        for (auto preset : InstrumentTracks::presetsIn ((Category) c))
            add (preset, (Category) c, InstrumentTracks::pickerShortName (preset), InstrumentPresets::get (preset).name);
    for (const auto choice : InstrumentTracks::vocoderChoices())
    {
        add (choice, Category::Vocoder, InstrumentTracks::pickerShortName (choice), InstrumentTracks::soundName (choice));
        sounds.back().button->setTooltip (juce::String (InstrumentTracks::soundName (choice))
                                          + ": sing into the track's microphone and play the notes on the keys");
    }
    for (int i = 0; i < pluginNames.size(); ++i)
        add (InstrumentUi::kPluginItemOffset + i, Category::Plugins, pluginNames[i], pluginNames[i]);
    status.setText (pluginNames.isEmpty()
                        ? juce::String ("No plugin instruments yet: Plugins... (top bar) scans your VST3 / AU folders")
                        : juce::String(),
                    juce::dontSendNotification);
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
    const auto vocoder = InstrumentTracks::vocoderChoice (engine, project, track);   // -1 with an instrument
    const auto preset = instrument == nullptr ? vocoder
                      : instrument->isPlugin() ? InstrumentUi::kPluginItemOffset + (InstrumentUi::playingPlugin ? InstrumentUi::playingPlugin (track) : -1)
                                               : instrument->getPresetIndex();
    const auto name = vocoder >= 0 ? juce::String (InstrumentTracks::soundName (vocoder))
                    : instrument == nullptr ? juce::String() : juce::String::fromUTF8 (instrument->displayName());

    const auto label = style == Style::Keys
                           ? (name.isNotEmpty() ? name : juce::String ("None (audio input)"))
                           : juce::String ("Instrument");
    if (style == Style::Keys)
        if (const auto text = trackName (project, track); owner.getText() != text)
            owner.setText (text, juce::dontSendNotification);
    if (heading.getText() != label)
    {
        heading.setText (label, juce::dontSendNotification);
        heading.setTooltip (style == Style::Keys ? label : juce::String());
    }
    heading.setColour (juce::Label::textColourId, name.isNotEmpty() ? Palette::track (track) : Palette::textDim);

    const bool on = InstrumentTracks::isSlotOn (engine, track);
    power.setToggleState (instrument != nullptr && on, juce::dontSendNotification);
    power.setButtonText (vocoder >= 0 ? "Reset" : on ? "On" : "Off");
    power.setEnabled (instrument != nullptr || vocoder >= 0);
    edit.setEnabled (instrument != nullptr || (vocoder >= 0 && onEditVocals != nullptr));
    const bool stepping = vocoder >= 0 || (instrument != nullptr && ! instrument->isPlugin());
    prev.setEnabled (stepping);
    next.setEnabled (stepping);
    edit.setButtonText (instrument != nullptr && instrument->isPlugin() ? "Editor" : "Edit");

    pan.setVisible (instrument != nullptr);
    if (instrument != nullptr)
        pan.show (engine.trackParams (track).playPan.load());
    if (preset != shownPreset || name != shownName)
    {
        if (shownPreset != -2)
            categoryChosen = false;   // changed elsewhere (another scene, the mixer): show where the new one is
        shownPreset = preset;
        shownName = name;
        power.setTooltip (vocoder >= 0 ? "Back to this sound as it came: its knobs, its effects and its own chord"
                                       : "Instrument on / off (off: the track stays an instrument track, silent)");
        edit.setTooltip (vocoder >= 0 ? "The Vocoder's key, chord and synth, and the vocal effects around it"
                                      : "A plugin instrument: its own editor. A built-in one: its panel (which keyboard plays it)");
        if (vocoder >= 0)
        {
            if (sound.indexOfItemId (kPresetBase + vocoder) >= 0) sound.setSelectedId (kPresetBase + vocoder, juce::dontSendNotification);
            else sound.setText (name, juce::dontSendNotification);
        }
        else if (instrument == nullptr)
            sound.setSelectedId (kNoneId, juce::dontSendNotification);
        else if (instrument->isPlugin())
            sound.setText (name, juce::dontSendNotification);
        else
            sound.setSelectedId (kPresetBase + preset, juce::dontSendNotification);
        if (style == Style::Keys)
        {
            const auto wanted = vocoder >= 0 ? Category::Vocoder
                              : instrument == nullptr ? category
                              : instrument->isPlugin() ? Category::Plugins
                                                       : InstrumentTracks::pickerCategory (preset);
            if (! categoryChosen)
                category = wanted;
            const auto lit = Palette::track (track).darker (0.25f);
            for (auto& s : sounds)
            {
                s.button->setToggleState (preset >= 0 && s.choice == preset, juce::dontSendNotification);
                s.button->setColour (juce::TextButton::buttonOnColourId, lit);
            }
            // the section that plays keeps the track's colour while another one is open
            for (int c = 0; c < InstrumentTracks::kPickerCategories; ++c)
                groupButtons[(size_t) c].setColour (juce::TextButton::textColourOffId,
                                                    name.isNotEmpty() && (Category) c == wanted ? Palette::track (track) : Palette::text);
            none.setToggleState (name.isEmpty(), juce::dontSendNotification);
            none.setColour (juce::TextButton::buttonOnColourId, lit);
        }
        for (int i = 0; i < kInstrumentMacros; ++i)
        {
            const auto macro = vocoder >= 0 ? juce::String (vocoderKnobName (i)) : instrument != nullptr ? juce::String::fromUTF8 (instrument->macroName (i)) : juce::String();
            const bool used = macro.isNotEmpty() && macro != "-";
            knobNames[(size_t) i].setText (used ? macro : juce::String(), juce::dontSendNotification);
            knobs[(size_t) i].setVisible (used);
            knobNames[(size_t) i].setVisible (used);
            knobs[(size_t) i].setColour (juce::Slider::rotarySliderFillColourId, Palette::track (track));
            knobs[(size_t) i].textFromValueFunction = vocoder < 0 ? std::function<juce::String (double)>()
                                                                  : [i] (double v) { return juce::String (vocoderKnobText (i, (float) v)); };
        }
        if (const auto kind = instrument != nullptr ? 1 : vocoder >= 0 ? 2 : 0; kind != shownKind)
        {
            shownKind = kind;
            if (onHeightChanged) onHeightChanged();
        }
        resized();
        repaint();
    }
    if (instrument != nullptr)
        for (int i = 0; i < kInstrumentMacros; ++i)
            if (! knobs[(size_t) i].isMouseButtonDown())
                knobs[(size_t) i].setValue (instrument->getMacro (i), juce::dontSendNotification);
    if (vocoder >= 0)
        for (int i = 0; i < kInstrumentMacros; ++i)
            if (! knobs[(size_t) i].isMouseButtonDown())
                knobs[(size_t) i].setValue (engine.getVocalChain (track)->getVocoderKnob (i), juce::dontSendNotification);
}

void InstrumentSlotView::timerCallback()
{
    if (! isShowing())
        return;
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
    // (not isShowing: nothing tells this view when a parent or the window comes on screen)
    if (isVisible())
    {
        refresh();
        startTimerHz (10);
    }
    else
        stopTimer();
}

int InstrumentSlotView::knobsHeight() const
{
    return hasInstrument() || hasVocoder() ? 58 : 0;
}

int InstrumentSlotView::preferredHeight() const
{
    return 12 + 26 + 4 + 28 + (knobsHeight() > 0 ? panHeight() + 6 + knobsHeight() : 0) + 8;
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
        g.setColour (hasInstrument() || hasVocoder() ? Palette::track (track).withAlpha (0.55f) : Palette::line);
        g.drawRoundedRectangle (r, 7.0f, 1.0f);
    };
    if (style == Style::Mixer)
        return panel (getLocalBounds());
    panel (getLocalBounds().withWidth (leftSide));
    panel (getLocalBounds().withLeft (getWidth() - rightSide));
    if (leftSide > 0)
    {
        g.setColour (Palette::line);
        g.fillRect (divider);
    }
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
    power.setBounds (top.removeFromRight (hasVocoder() ? 60 : 48).reduced (1, 1));
    heading.setBounds (top);
    r.removeFromTop (4);
    auto row = r.removeFromTop (28);
    next.setBounds (row.removeFromRight (30).reduced (1, 1));
    prev.setBounds (row.removeFromRight (30).reduced (1, 1));
    row.removeFromRight (4);
    sound.setBounds (row.reduced (0, 1));
    if (knobsHeight() > 0)
    {
        pan.setBounds (r.removeFromTop (panHeight()));
        r.removeFromTop (6);
        auto area = r.removeFromTop (knobsHeight());
        const auto w = area.getWidth() / kInstrumentMacros;
        for (int i = 0; i < kInstrumentMacros; ++i)
            layoutKnob (i, area.removeFromLeft (w));
    }
}

int InstrumentSlotView::fitSounds (Category group, juce::Rectangle<int> area, int& columns, int& rowHeight)
{
    int rows = 1;
    // whole names when the section fits with them, else the short ones
    for (const bool whole : { true, false })
    {
        int count = 0, widest = 1;
        for (auto& s : sounds)
            if (s.group == group)
            {
                if (group != Category::Plugins)
                    s.button->setButtonText (whole ? s.button->getTitle() : juce::String (InstrumentTracks::pickerShortName (s.choice)));
                widest = juce::jmax (widest, widthFor (s.button->getButtonText(), kTallestRow));
                ++count;
            }
        const bool fits = widest <= area.getWidth();
        columns = juce::jlimit (1, juce::jlimit (1, kColumns, count), area.getWidth() / widest);
        // no more columns than the height asks for: wide buttons before low ones
        while (columns > 1 && ((count + columns - 2) / (columns - 1)) * kTallestRow <= area.getHeight())
            --columns;
        rows = juce::jmax (1, (count + columns - 1) / columns);
        rowHeight = area.getHeight() / rows < kLowestRow ? 22   // (a long plugin list goes on under More...)
                                                         : juce::jmin (kTallestRow, area.getHeight() / rows);
        if (fits && rows * rowHeight <= area.getHeight() && rowHeight >= 22)
            break;
    }
    return rows;
}

void InstrumentSlotView::layoutSounds (juce::Rectangle<int> area)
{
    for (auto& s : sounds)
        s.button->setVisible (false);
    for (auto& b : groupButtons)
        b.setVisible (leftSide > 0);
    none.setVisible (leftSide > 0);
    status.setVisible (false);
    more.setVisible (false);
    hiddenSounds.clear();
    if (leftSide <= 0)
        return;

    // the sections, with None under them
    const auto tabHeight = juce::jlimit (kLowestRow, kTallestRow, area.getHeight() / (InstrumentTracks::kPickerCategories + 1));
    int tabWidth = widthFor (none.getButtonText(), tabHeight);
    for (const auto& b : groupButtons)
        tabWidth = juce::jmax (tabWidth, widthFor (b.getButtonText(), tabHeight));
    auto tabs = area.removeFromLeft (juce::jmax (tabWidth, juce::jmin (110, area.getWidth() * 3 / 10)));
    for (int c = 0; c < InstrumentTracks::kPickerCategories; ++c)
    {
        groupButtons[(size_t) c].setBounds (tabs.removeFromTop (tabHeight).reduced (1));
        groupButtons[(size_t) c].setToggleState (c == (int) category, juce::dontSendNotification);
    }
    none.setBounds (tabs.removeFromTop (tabHeight).reduced (1));
    divider = area.removeFromLeft (9).withSizeKeepingCentre (1, area.getHeight());

    if (category == Category::Plugins && status.getText().isNotEmpty())
    {
        status.setVisible (true);
        status.setBounds (area);
    }
    std::vector<size_t> list;
    for (size_t i = 0; i < sounds.size(); ++i)
        if (sounds[i].group == category)
            list.push_back (i);
    if (list.empty())
        return;
    int columns = 1, rowHeight = kTallestRow;
    const auto needed = fitSounds (category, area, columns, rowHeight), room = juce::jmax (1, area.getHeight() / rowHeight);
    const bool overflow = needed > room;
    const auto placed = overflow ? (size_t) juce::jmax (0, (room - 1) * columns) : list.size();
    const auto width = area.getWidth() / columns;
    const auto cell = [&] (size_t i)
    {
        return juce::Rectangle<int> (area.getX() + (int) i % columns * width, area.getY() + (int) i / columns * rowHeight, width, rowHeight).reduced (1);
    };
    for (size_t i = 0; i < placed; ++i)
    {
        sounds[list[i]].button->setBounds (cell (i));
        sounds[list[i]].button->setVisible (true);
    }
    if (! overflow)
        return;
    hiddenSounds.assign (list.begin() + (std::ptrdiff_t) placed, list.end());
    more.setVisible (true);
    more.setColour (juce::TextButton::buttonOnColourId, Palette::track (track).darker (0.25f));
    more.setToggleState (std::any_of (hiddenSounds.begin(), hiddenSounds.end(), [this] (size_t i) { return sounds[i].button->getToggleState(); }),
                         juce::dontSendNotification);
    more.setBounds (cell (placed).withWidth (area.getWidth() - 2));
}

void InstrumentSlotView::layoutKeys()
{
    constexpr int kTallestKnob = 110, kSmallestCell = 52, kAboveKnobs = 22 + 4 + 28 + PlayPanSlider::kHeight + 6, kOwner = 16;
    auto r = getLocalBounds();
    const auto left = r.removeFromLeft (leftSide), right = r.removeFromRight (rightSide);
    middle = r.withTrimmedLeft (leftSide > 0 ? kKeyboardGap : 0).withTrimmedRight (rightSide > 0 ? kKeyboardGap : 0);

    layoutSounds (left.reduced (6, 6));

    // right: whose sound it is, the slot's buttons, its pan, the knobs in pairs with + instrument track after the last
    // (in threes where it is wide, or too low for that, then without the track's name)
    auto slot = right.reduced (10, 8);
    const bool low = slot.getHeight() - kOwner - kAboveKnobs < 3 * kSmallestCell;
    const int columns = low || slot.getWidth() >= 3 * 84 ? 3 : 2, knobRows = 6 / columns;   // (a wide panel: larger knobs in two rows)
    owner.setVisible (! low);
    if (! low)
        owner.setBounds (slot.removeFromTop (kOwner));
    heading.setBounds (slot.removeFromTop (22));
    slot.removeFromTop (4);
    auto buttons = slot.removeFromTop (28);
    const bool reset = hasVocoder();   // (a longer word than On)
    const auto step = reset ? juce::jmax (31, buttons.getWidth() / 6) : buttons.getWidth() / 5;
    prev.setBounds (buttons.removeFromLeft (step).reduced (1, 1));
    next.setBounds (buttons.removeFromLeft (step).reduced (1, 1));
    power.setBounds (buttons.removeFromLeft (buttons.getWidth() * (reset ? 56 : 45) / 100).reduced (1, 1));
    edit.setBounds (buttons.reduced (1, 1));
    pan.setBounds (slot.removeFromTop (PlayPanSlider::kHeight));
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
    if (! isTimerRunning())
        problems.add ("the panels do not follow the track");
    const auto check = [&] (const juce::Component& c, const juce::String& name, juce::Point<int> smallest)
    {
        if (c.isVisible() && (! getLocalBounds().contains (c.getBounds()) || c.getBounds().intersects (middle)
                              || c.getWidth() < smallest.x || c.getHeight() < smallest.y))
            problems.add (name + " at " + c.getBounds().toString());
    };
    const auto isCut = [this] (juce::TextButton& b)
    {
        auto* look = dynamic_cast<LoopMindLookAndFeel*> (&getLookAndFeel());
        return look == nullptr || look->isTextCut (b);
    };
    const auto checkSounds = [&] (const juce::String& state)
    {
        for (const auto& s : sounds)
        {
            check (*s.button, state + s.button->getTitle(), { 40, 16 });
            if (s.group != Category::Plugins && s.button->isVisible() && isCut (*s.button))
                problems.addIfNotAlreadyThere (state + s.button->getTitle() + ": its text is cut");
            if (s.group == category && ! s.button->isVisible() && ! more.isVisible())
                problems.add (state + s.button->getTitle() + " has no button");
        }
        for (auto& b : groupButtons)
        {
            check (b, state + b.getTitle(), { 40, 15 });
            if (! b.isVisible() || isCut (b))
                problems.addIfNotAlreadyThere (state + b.getTitle() + ": its text is cut");
        }
        if (more.isVisible() && category != Category::Plugins)
            problems.add (state + "sounds are under More...");
        if (hiddenSounds.empty() == more.isVisible())
            problems.add (state + "More... lists " + juce::String (hiddenSounds.size()) + " sounds");
        check (more, state + "More...", { 40, 16 });
        check (none, state + "None", { 40, 15 });
        juce::Array<juce::Component*> list;
        for (auto* c : getChildren())
            if (c->isVisible() && c->getRight() <= leftSide)
                list.add (c);
        for (int a = 0; a < list.size(); ++a)
            for (int b = a + 1; b < list.size(); ++b)
                if (list[a]->getBounds().intersects (list[b]->getBounds()))
                    problems.addIfNotAlreadyThere (state + list[a]->getBounds().toString() + " covers " + list[b]->getBounds().toString());
    };
    // every group in turn, without plugin instruments, with a few and with more than there is room for
    const auto was = category;
    const bool wasChosen = categoryChosen;
    const auto scanned = pluginNames;
    for (const int plugins : { 0, 3, 60 })
    {
        pluginNames.clear();
        for (int i = 0; i < plugins; ++i)
            pluginNames.add ("Plugin " + juce::String (i + 1));
        rebuildSoundButtons();
        for (int c = 0; c < InstrumentTracks::kPickerCategories; ++c)
        {
            category = (Category) c;
            categoryChosen = true;
            resized();
            const auto state = juce::String (InstrumentTracks::pickerCategoryName (category)) + ", " + juce::String (plugins) + " plugins";
            checkSounds (state + ": ");
            // a screen lower than the view's minimum
            layoutSounds (getLocalBounds().withWidth (leftSide).withHeight (190).reduced (6, 6));
            checkSounds (state + ", low: ");
        }
    }
    category = was;
    categoryChosen = wasChosen;
    pluginNames = scanned;
    rebuildSoundButtons();
    refresh();
    resized();
    check (heading, "sound name", { 120, 20 });
    if (! owner.isVisible())
        problems.add ("the track's name has no room");
    for (auto* b : { &prev, &next, &power, &edit })
        check (*b, b->getButtonText(), { 24, 24 });
    for (auto* b : { &prev, &next, &power, &edit })
        if (b->isVisible() && isCut (*b))
            problems.add (b->getButtonText() + ": its text is cut");
    check (pan, "pan", { 120, PlayPanSlider::kHeight });
    check (newTrack, "+ instrument track", { 48, 24 });
    for (const auto& k : knobs)
        check (k, "knob", { 36, 36 });
    return problems.joinIntoString ("; ");
}
} // namespace lm
