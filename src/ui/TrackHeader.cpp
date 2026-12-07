#include "TrackHeader.h"
#include "InputSelector.h"
#include "VolumeSlider.h"
#include "InstrumentPanel.h"
#include "InstrumentSlotView.h"
#include "../model/InstrumentTracks.h"
#include "../model/SongModel.h"

namespace lm
{
namespace
{
/** A combo box's items as a submenu: ids offset by `base`, its choice ticked. */
void addComboItems (juce::PopupMenu& menu, juce::ComboBox& combo, int base)
{
    auto* root = combo.getRootMenu();
    if (root == nullptr)
        return;
    for (juce::PopupMenu::MenuItemIterator it (*root); it.next();)
    {
        const auto& item = it.getItem();
        if (item.isSectionHeader)
            menu.addSectionHeader (item.text);
        else if (item.isSeparator)
            menu.addSeparator();
        else if (item.itemID != 0)
            menu.addItem (base + item.itemID, item.text, item.isEnabled, item.itemID == combo.getSelectedId());
    }
}

/** A pan knob: a ring, an arc from the centre to the value and a pointer. */
struct PanKnobLookAndFeel : juce::LookAndFeel_V4
{
    void drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float startAngle, float endAngle,
                           juce::Slider& slider) override
    {
        const auto bounds = juce::Rectangle<int> (x, y, w, h).toFloat().reduced (3.0f);
        const auto radius = std::min (bounds.getWidth(), bounds.getHeight()) * 0.5f;
        const auto centre = bounds.getCentre();
        const auto mid = 0.5f * (startAngle + endAngle);
        const auto angle = startAngle + pos * (endAngle - startAngle);
        const auto thickness = 2.5f;
        const auto arcRadius = radius - thickness * 0.5f;
        juce::Path ring, arc;
        ring.addCentredArc (centre.x, centre.y, arcRadius, arcRadius, 0.0f, startAngle, endAngle, true);
        arc.addCentredArc (centre.x, centre.y, arcRadius, arcRadius, 0.0f, mid, angle, true);
        g.setColour (Palette::line.brighter (0.2f));
        g.strokePath (ring, juce::PathStrokeType (thickness));
        g.setColour (slider.findColour (juce::Slider::rotarySliderFillColourId));
        g.strokePath (arc, juce::PathStrokeType (thickness));
        juce::Path pointer;
        pointer.addRectangle (-1.0f, -radius + 1.0f, 2.0f, radius * 0.5f);
        g.setColour (Palette::text);
        g.fillPath (pointer, juce::AffineTransform::rotation (angle).translated (centre));
    }
};

PanKnobLookAndFeel& panKnobLookAndFeel()
{
    static PanKnobLookAndFeel instance;
    return instance;
}
}

juce::LookAndFeel& sharedPanKnobLookAndFeel()
{
    return panKnobLookAndFeel();
}

juce::String TrackHeader::storedName() const
{
    return song ? SongNames::songTrack (project, track) : project.trackNames[(size_t) track];
}

juce::Colour TrackHeader::colour() const
{
    return song ? songTrackColour (project, track) : Palette::track (track);
}

void TrackHeader::beginRename()
{
    name.showEditor();
}

TrackHeader::TrackHeader (Engine& e, ProjectInfo& info, int trackIndex, bool songTrack)
    : engine (e), project (info), track (trackIndex), song (songTrack)
{
    name.setText (storedName(), juce::dontSendNotification);
    name.setFont (uiFont (Type::label, true));
    name.setEditable (false, true, false);
    name.setTooltip ("Double-click to rename");
    name.onTextChange = [this]
    {
        if (song)
        {
            if (onRename) onRename (name.getText().trim());
            return;
        }
        project.trackNames[(size_t) track] = name.getText();
        if (onEdited) onEdited();
    };
    addAndMakeVisible (name);
    if (song)
        name.addMouseListener (this, false);   // a click on the name selects the track too
    fxSummary.setFont (uiFont (Type::caption));
    fxSummary.setColour (juce::Label::textColourId, Palette::textDim);
    fxSummary.setMinimumHorizontalScale (Type::minimumScale);
    fxSummary.setInterceptsMouseClicks (false, false);   // a click: the instrument's panel, or the track's FX
    addAndMakeVisible (fxSummary);

    input.setTextWhenNoChoicesAvailable ("No input channels");
    input.onChange = [this]
    {
        const auto id = input.getSelectedId();
        if (id <= 0 || ! input.isItemEnabled (id)) return;
        if (id == kInstrumentInputId)
        {
            if (! song && engine.getTrackInstrument (track) == nullptr)
                chooseInstrument (InstrumentUi::lastPreset ? InstrumentUi::lastPreset() : InstrumentPresets::defaultIndex());
            else
                refreshInputSelection();
            return;
        }
        if (! song && engine.getTrackInstrument (track) != nullptr)
        {
            refreshInputSelection();   // read-only while the instrument slot is in use
            return;
        }
        const auto channel = (id - 1) / 2;
        const auto stereo = id % 2 == 0;
        auto& p = params();
        if (channel == p.inputChannel.load() && stereo == p.stereoInput.load()) return;
        if (song)
            engine.setSongTrackInput (track, channel, stereo);
        else
            engine.setTrackInput (track, channel, stereo);   // a free input starts monitoring, a monitored one is not taken over
        if (onInputChosen) onInputChosen (channel, stereo);
        if (onEdited) onEdited();
        refresh();
    };
    output.onChange = [this]
    {
        const auto id = output.getSelectedId();
        if (id <= 0) return;
        auto& out = params();
        if (id <= kMixerOutputCount)
        {
            out.outputChannel.store ((id - 1) * 2);
            out.outputBus.store (kMixerHardware);
        }
        else
        {
            out.outputBus.store (id - kMixerOutputCount - 1);
        }
        if (onEdited) onEdited();
    };

    styleToggle (monitor, Palette::accent);
    styleToggle (mute, Palette::muted);
    styleToggle (solo, Palette::stopped.darker (0.45f));
    monitor.setTooltip ("Hear the live input through LoopMind. The mixer's Live FX switch controls its effects.");
    mute.setTooltip ("Mute");
    solo.setTooltip ("Solo");
    more.setTooltip ("Edit FX, Replay FX, input and output, duplicate, instruments (or right-click the track)");

    monitor.onClick = [this]
    {
        // one monitoring track per input: the engine turns it off on the others that share it
        if (song)
            engine.setSongTrackMonitor (track, monitor.getToggleState());
        else
            engine.setTrackMonitor (track, monitor.getToggleState());
        if (onEdited) onEdited();
    };
    mute.onClick = [this] { params().mute.store (mute.getToggleState()); };
    solo.onClick = [this] { params().solo.store (solo.getToggleState()); };
    more.onClick = [this] { showTrackMenu (&more); };
    for (auto* b : std::initializer_list<juce::Button*> { &monitor, &mute, &solo, &more })
        addAndMakeVisible (b);
    if (song)
    {
        monitor.setTooltip ("Hear the live input through this SONG track's effects while it is the selected track");
        solo.setTooltip ("Solo among the SONG tracks");
        more.setTooltip ("Rename, delete, input and output (or right-click the track)");
        fxButton.setTooltip ("Edit this SONG track's effects");
        fxButton.onClick = [this] { if (onEditFx) onEditFx(); };
        addAndMakeVisible (fxButton);
    }

    configureTrackVolumeSlider (volume);
    volume.setPopupDisplayEnabled (true, false, nullptr);
    volume.setValue (VolumeLaw::gainToFader (params().volume.load()), juce::dontSendNotification);
    volume.setTooltip ("Volume: 0 dB in the middle, up to +12 dB (double-click for 0 dB). Pan: the knob beside it");
    volume.onValueChange = [this] { params().volume.store (VolumeLaw::faderToGain (volume.getValue())); };
    addAndMakeVisible (volume);

    pan.setLookAndFeel (&panKnobLookAndFeel());
    pan.setRange (-100.0, 100.0, 1.0);
    pan.setDoubleClickReturnValue (true, 0.0);
    pan.setPopupDisplayEnabled (true, false, nullptr);
    pan.textFromValueFunction = [] (double v)
    {
        const auto n = (int) std::lround (v);
        return n == 0 ? juce::String ("C") : (n < 0 ? "L " : "R ") + juce::String (std::abs (n));
    };
    pan.setTitle ("Pan");
    pan.setTooltip ("Pan. Double-click to centre.");
    pan.setValue (params().pan.load() * 100.0, juce::dontSendNotification);
    pan.onValueChange = [this] { params().pan.store ((float) (pan.getValue() / 100.0)); };
    addAndMakeVisible (pan);

    for (auto* c : getChildren())
        c->setWantsKeyboardFocus (false);

    refresh();
}

TrackHeader::~TrackHeader()
{
    pan.setLookAndFeel (nullptr);
}

void TrackHeader::styleToggle (juce::TextButton& b, juce::Colour onColour)
{
    b.setClickingTogglesState (true);
    b.setColour (juce::TextButton::buttonOnColourId, onColour);
}

void TrackHeader::setChannelNames (const juce::StringArray& inputs, const juce::StringArray& outputs,
                                  const juce::BigInteger& activeInputs)
{
    if (inputs != inputNames || activeInputs != activeInputChannels)
    {
        inputNames = inputs;
        activeInputChannels = activeInputs;
        rebuildInputCombo();
        refreshInputSelection();
    }
    if (outputs != outputNames)
    {
        outputNames = outputs;
        rebuildOutputCombo();
    }
}

void TrackHeader::rebuildInputCombo()
{
    // the audio inputs, then (LOOPER) an instrument in place of an input; the instrument
    // itself lives in the track's instrument slot (FX panel, Keys)
    populateInputSelector (input, inputNames, activeInputChannels);
    if (! song)
    {
        // starting with an instrument instead of an input: pick it where the input is picked
        input.addSeparator();
        input.addItem ("Instrument (keys play this track)", kInstrumentInputId);
    }
}

juce::String TrackHeader::lastPresetName()
{
    const auto last = InstrumentUi::lastPreset ? InstrumentUi::lastPreset() : InstrumentPresets::defaultIndex();
    return InstrumentPresets::get (last).name;
}

void TrackHeader::chooseInstrument (int preset)
{
    const bool wasAudio = engine.getTrackInstrument (track) == nullptr;   // (LOOPER tracks only)
    if (! InstrumentSlotView::choose (engine, project, track, preset))
    {
        refreshInputSelection();
        return;
    }
    refresh();
    if (onEdited) onEdited();
    if (wasAudio && preset >= 0)
    {
        // the keys play the selected instrument track: select it, ready to play and arm
        Command c;
        c.type = Command::Type::Select;
        c.track = track;
        c.scene = engine.transport().selectedScene.load();
        engine.post (c);
        if (InstrumentUi::showMessage)
            InstrumentUi::showMessage ("Track " + juce::String (track + 1) + " is now an instrument track - play the keyboard, "
                                       "arm it to record (right-click: Back to an audio input)");
    }
    if (wasAudio && preset >= 0 && preset < InstrumentUi::kPluginItemOffset)
        showInstrumentPanel();
}

void TrackHeader::showInstrumentPanel()
{
    if (engine.getTrackInstrument (track) == nullptr)
        return;
    const juce::Component::SafePointer<TrackHeader> safe (this);
    InstrumentPanel::show (engine, project, track, compact ? static_cast<juce::Component&> (more) : static_cast<juce::Component&> (fxSummary), [safe] { if (safe != nullptr && safe->onEdited) safe->onEdited(); });
}

void TrackHeader::refreshInputSelection()
{
    const auto* instrument = song ? nullptr : engine.getTrackInstrument (track);
    if (instrument != nullptr)
    {
        // read-only: the instrument slot is the source (None there returns to the input)
        const auto label = "Instrument: " + juce::String::fromUTF8 (instrument->displayName())
                           + (InstrumentTracks::isSlotOn (engine, track) ? juce::String() : juce::String (" (off)"));
        if (input.getText() != label || input.getSelectedId() != 0)
            input.setText (label, juce::dontSendNotification);
        return;
    }
    const auto& in = params();
    const auto channel = in.inputChannel.load();
    const auto stereo = in.stereoInput.load();
    const auto channels = std::min (inputNames.size(), kMaxDeviceChannels);
    const auto validChannel = channel >= 0 && channel < kMaxDeviceChannels;
    if (validChannel && channel + (stereo ? 1 : 0) < channels)
    {
        const auto id = channel * 2 + (stereo ? 2 : 1);
        if (input.getSelectedId() != id)
            input.setSelectedId (id, juce::dontSendNotification);
        return;
    }

    // A project can refer to a channel that is missing from the current interface.
    const auto label = inputRouteLabel (inputNames, activeInputChannels, channel, stereo);
    if (input.getText() != label)
        input.setText (label, juce::dontSendNotification);
}

void TrackHeader::rebuildOutputCombo()
{
    busNames = project.busNames;
    output.clear (juce::dontSendNotification);
    const auto channels = juce::jlimit (2, kMaxDeviceChannels, outputNames.size());
    for (int i = 0; i < channels; i += 2)
    {
        auto label = "Out " + juce::String (i + 1);
        if (i + 1 < channels) label += "/" + juce::String (i + 2);
        output.addItem (label, i / 2 + 1);
    }
    output.addSeparator();
    for (int i = 0; i < kMixerBusCount; ++i)
        output.addItem (busNames[(size_t) i], kMixerOutputCount + i + 1);
}

void TrackHeader::refresh()
{
    const auto& tp = params();
    refreshInputSelection();

    // what the track plays: its input (or instrument) and the effects on in the stored chain
    // (the board's live switches show in the FX panel)
    const auto dot = juce::String::fromUTF8 (" \xc2\xb7 ");
    const auto effects = song ? (track < (int) project.songTracks.size() ? fxActiveCount (project.songTracks[(size_t) track].fx) : 0)
                              : fxActiveCount (project.trackFxForScene (track, engine.transport().selectedScene.load()));
    auto summary = effects == 0 ? juce::String ("dry")
                                : juce::String (effects) + (effects == 1 ? " effect" : " effects");
    if (const auto instrument = song ? juce::String() : InstrumentTracks::describe (engine, track); instrument.isNotEmpty())
        summary = juce::String::fromUTF8 ("\xe2\x99\xaa ") + instrument + dot + summary
                  + juce::String::fromUTF8 ("  \xe2\x96\xb8 sound");
    else if (input.getText().isNotEmpty())
        summary = input.getText().replace ("  ", " ") + dot + summary;
    fxSummary.setText (summary, juce::dontSendNotification);
    if (summaryText != summary)
    {
        summaryText = summary;
        updateNameTooltip();
    }
    fxSummary.setColour (juce::Label::textColourId, ! song && engine.getTrackInstrument (track) != nullptr ? Palette::text : Palette::textDim);
    fxButton.setButtonText (effects == 0 ? juce::String ("FX") : "FX " + juce::String (effects));

    if (name.getText() != storedName() && ! name.isBeingEdited())
        name.setText (storedName(), juce::dontSendNotification);

    if (busNames != project.busNames)
        rebuildOutputCombo();
    const auto bus = tp.outputBus.load();
    const auto outId = bus == kMixerHardware ? tp.outputChannel.load() / 2 + 1 : kMixerOutputCount + bus + 1;
    if (output.getSelectedId() != outId)
        output.setSelectedId (outId, juce::dontSendNotification);

    monitor.setToggleState (tp.monitor.load(), juce::dontSendNotification);
    mute.setToggleState (tp.mute.load(), juce::dontSendNotification);
    solo.setToggleState (tp.solo.load(), juce::dontSendNotification);

    if (const auto position = VolumeLaw::gainToFader (tp.volume.load());
        ! volume.isMouseButtonDown() && std::abs (volume.getValue() - position) > 1.0e-4)
        volume.setValue (position, juce::dontSendNotification);

    if (const auto position = (double) tp.pan.load() * 100.0;
        ! pan.isMouseButtonDown() && std::abs (pan.getValue() - position) > 0.5)
        pan.setValue (position, juce::dontSendNotification);

    repaint();
}

void TrackHeader::updateNameTooltip()
{
    name.setTooltip (compact ? "Double-click to rename. " + summaryText : juce::String ("Double-click to rename"));
}

void TrackHeader::paint (juce::Graphics& g)
{
    const bool selectedHere = song ? (isSelected != nullptr && isSelected()) : engine.transport().selectedTrack.load() == track;
    const auto r = getLocalBounds().toFloat().reduced (3.0f);
    g.setColour (selectedHere ? Palette::panelLight : Palette::panel);
    g.fillRoundedRectangle (r, 8.0f);
    g.setColour (song && selectedHere ? colour().withAlpha (0.8f) : Palette::line);
    g.drawRoundedRectangle (r, 8.0f, 1.0f);
    g.setColour (colour());
    g.fillRoundedRectangle (r.withWidth (3.0f).reduced (0.0f, 7.0f), 1.5f);
    if (song && selectedHere)
    {
        // the record target: a dot at the right of the name, lit while a take runs on it
        const auto status = engine.songRecordStatus();
        const bool live = (status.active || status.requested) && status.songTrack == track;
        const auto dotArea = name.getBounds().toFloat().withLeft (name.getRight() + 1.0f).withWidth (14.0f);
        const auto dotBounds = dotArea.withSizeKeepingCentre (9.0f, 9.0f);
        g.setColour (live ? Palette::recording : Palette::recording.withAlpha (0.35f));
        g.fillEllipse (dotBounds);
        g.setColour (Palette::recording);
        g.drawEllipse (dotBounds, 1.0f);
    }
}

void TrackHeader::mouseDown (const juce::MouseEvent& e)
{
    if (song)
    {
        if (onSelect)
            onSelect();
        if (e.mods.isPopupMenu())
            showTrackMenu (nullptr);
        else if (fxSummary.isVisible() && fxSummary.getBounds().contains (e.getPosition()))
        {
            // the input line: the same click-to-choose as a LOOPER header
            juce::PopupMenu inputs;
            addComboItems (inputs, input, kInputBase);
            if (inputs.getNumItems() > 0)
            {
                const juce::Component::SafePointer<TrackHeader> safe (this);
                inputs.showMenuAsync (juce::PopupMenu::Options().withTargetScreenArea (localAreaToGlobal (fxSummary.getBounds())),
                                      [safe] (int result) { if (safe != nullptr && result != 0) safe->trackMenuChosen (result, 0); });
            }
        }
        return;
    }
    Command c;
    c.type = Command::Type::Select;
    c.track = track;
    c.scene = engine.transport().selectedScene.load();
    engine.post (c);

    if (! e.mods.isPopupMenu())
    {
        // the summary line: the instrument's sound and knobs, or the track's FX in the Mixer
        if (fxSummary.isVisible() && fxSummary.getBounds().contains (e.getPosition()))
        {
            if (engine.getTrackInstrument (track) != nullptr)
                showInstrumentPanel();
            else if (onEditFx)
                onEditFx();
        }
        return;
    }
    showTrackMenu (nullptr);
}

juce::PopupMenu TrackHeader::trackMenu()
{
    if (song)
    {
        juce::PopupMenu menu, inputs, outputs;
        addComboItems (inputs, input, kInputBase);
        addComboItems (outputs, output, kOutputBase);
        menu.addSectionHeader (storedName());
        menu.addItem (2, "Edit FX (Mixer)");
        menu.addItem (8, juce::String::fromUTF8 ("Rename\xe2\x80\xa6"));
        menu.addSubMenu ("Input: " + input.getText().replace ("  ", " "), inputs, inputs.getNumItems() > 0);
        menu.addSubMenu ("Output: " + output.getText(), outputs, outputs.getNumItems() > 0);
        menu.addSeparator();
        menu.addItem (9, "Delete track");
        return menu;
    }
    const auto* instrument = engine.getTrackInstrument (track);
    const auto& params = engine.trackParams (track);
    const bool canAdd = engine.transport().numTracks.load() < kMaxTracks;
    juce::PopupMenu menu;
    menu.addSectionHeader (project.trackNames[(size_t) track]);
    menu.addItem (2, "Edit FX (Mixer)");
    menu.addItem (6, "Replay FX on loop playback (off: hear the dry recording)", true, params.replayFx.load());
    juce::PopupMenu inputs, outputs;
    addComboItems (inputs, input, kInputBase);
    addComboItems (outputs, output, kOutputBase);
    menu.addSubMenu (instrument != nullptr ? juce::String ("Input (instrument track)") : "Input: " + input.getText().replace ("  ", " "),
                     inputs, instrument == nullptr && inputs.getNumItems() > 0);
    menu.addSubMenu ("Output: " + output.getText(), outputs, outputs.getNumItems() > 0);

    // this track: an instrument in place of its input (or the instrument it plays), then
    // new tracks, so "make this one an instrument" is never mistaken for "add one"
    menu.addSeparator();
    juce::PopupMenu change, add;
    InstrumentUi::addPresetItems (change, kChangeBase, instrument != nullptr && ! instrument->isPlugin() ? instrument->getPresetIndex() : -1);
    if (instrument != nullptr)
    {
        menu.addItem (3, "Instrument sound and knobs...");
        menu.addSubMenu ("Change instrument", change);
        menu.addItem (4, "Back to an audio input");
    }
    else
    {
        menu.addItem (kMakeInstrumentItem, "Make this an instrument track (" + lastPresetName() + ")");
        menu.addSubMenu ("Make this an instrument track with...", change);
    }
    menu.addSeparator();
    menu.addItem (1, "Duplicate track (same FX and settings, no clips)", canAdd);
    menu.addItem (5, "Add a new instrument track (" + lastPresetName() + ")", canAdd);
    InstrumentUi::addPresetItems (add, kAddBase);
    menu.addSubMenu ("Add a new instrument track with...", add, canAdd);
    menu.addSeparator();
    menu.addItem (7, "Remove the last track (when empty)", engine.transport().numTracks.load() > 1);
    return menu;
}

void TrackHeader::showTrackMenu (juce::Component* target)
{
    const auto last = InstrumentUi::lastPreset ? InstrumentUi::lastPreset() : InstrumentPresets::defaultIndex();
    const juce::Component::SafePointer<TrackHeader> safe (this);
    auto options = juce::PopupMenu::Options();
    if (target != nullptr)
        options = options.withTargetComponent (target);
    trackMenu().showMenuAsync (options, [safe, last] (int result)
    {
        if (safe != nullptr && result != 0)
            safe->trackMenuChosen (result, last);
    });
}

void TrackHeader::trackMenuChosen (int result, int last)
{
    if (result == 1 && onDuplicate)
        onDuplicate();
    if (result == 2 && onEditFx)
        onEditFx();
    if (result == 3)
        showInstrumentPanel();
    if (result == 4)
        chooseInstrument (InstrumentTracks::kNoInstrument);
    if (result == kMakeInstrumentItem)
        chooseInstrument (last);
    if (result == 6)
    {
        auto& replay = params().replayFx;
        replay.store (! replay.load());
        if (onEdited) onEdited();
    }
    if (result == 7 && onRemoveLast)
        onRemoveLast();
    if (result == 8)
        beginRename();
    if (result == 9 && onDelete)
        onDelete();
    if (result >= kInputBase && result < kOutputBase)
        input.setSelectedId (result - kInputBase, juce::sendNotificationSync);
    if (result >= kOutputBase && result < kChangeBase)
        output.setSelectedId (result - kOutputBase, juce::sendNotificationSync);
    if (result >= kChangeBase && result < kAddBase)
        chooseInstrument (result - kChangeBase);
    if (result == 5 || result >= kAddBase)
    {
        const auto chosen = result == 5 ? last : result - kAddBase;
        const bool plugin = chosen >= InstrumentUi::kPluginItemOffset;
        const auto preset = plugin ? InstrumentPresets::defaultIndex() : chosen;
        int created = -1;
        juce::String error;
        if (! InstrumentTracks::addInstrumentTrack (engine, project, preset, created, error))
        {
            if (InstrumentUi::showMessage) InstrumentUi::showMessage (error);
            return;
        }
        if (plugin)
        {
            // the new track plays the plugin instead of the built-in sound
            if (InstrumentUi::choosePlugin)
                InstrumentUi::choosePlugin (engine, project, created, chosen - InstrumentUi::kPluginItemOffset);
            if (onEdited) onEdited();
            return;
        }
        if (InstrumentUi::presetChosen) InstrumentUi::presetChosen (preset);
        if (InstrumentUi::showMessage)
            InstrumentUi::showMessage ("Track " + juce::String (created + 1) + " plays " + InstrumentPresets::get (preset).name
                                       + " - arm it and play the keyboard");
        if (onEdited) onEdited();
    }
    refresh();
}

void TrackHeader::resized()
{
    auto r = getLocalBounds().reduced (11, 5);
    const bool wasCompact = compact;
    compact = getHeight() < 100;
    if (wasCompact != compact)
        updateNameTooltip();
    fxSummary.setVisible (! compact);

    if (compact)
    {
        name.setBounds (song ? r.removeFromTop (18).withTrimmedRight (16) : r.removeFromTop (18));
        fxSummary.setBounds ({});
        r.removeFromTop (2);
    }
    else
    {
        name.setBounds (song ? r.removeFromTop (24).withTrimmedRight (16) : r.removeFromTop (24));
        fxSummary.setBounds (r.removeFromTop (16));
        r.removeFromTop (3);
    }

    // the essentials, big enough to hit: MON, M, S and the menu
    auto buttons = r.removeFromTop (juce::jmin (compact || song ? 22 : 28, r.getHeight() - (compact ? 0 : 16)));
    if (song)
    {
        const auto unit = buttons.getWidth() / 12;
        monitor.setBounds (buttons.removeFromLeft (unit * 3).reduced (1, 0));
        mute.setBounds (buttons.removeFromLeft (unit * 2).reduced (1, 0));
        solo.setBounds (buttons.removeFromLeft (unit * 2).reduced (1, 0));
        fxButton.setBounds (buttons.removeFromLeft (unit * 3).reduced (1, 0));
        more.setBounds (buttons.reduced (1, 0));
    }
    else
    {
        const auto unit = buttons.getWidth() / 10;
        monitor.setBounds (buttons.removeFromLeft (unit * 3).reduced (1, 0));
        mute.setBounds (buttons.removeFromLeft (unit * 2).reduced (1, 0));
        solo.setBounds (buttons.removeFromLeft (unit * 2).reduced (1, 0));
        buttons.removeFromLeft (unit / 2);
        more.setBounds (buttons.reduced (1, 0));
    }

    r.removeFromTop (compact ? 2 : 3);
    auto row = r.removeFromTop (juce::jmin (24, r.getHeight()));
    pan.setBounds (row.removeFromRight (24).withSizeKeepingCentre (24, juce::jmin (24, row.getHeight())));
    row.removeFromRight (4);
    volume.setBounds (row);
}
} // namespace lm
