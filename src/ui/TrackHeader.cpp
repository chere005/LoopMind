#include "TrackHeader.h"
#include "AddButtons.h"
#include "InputSelector.h"
#include "VolumeSlider.h"
#include "InstrumentPanel.h"
#include "InstrumentSlotView.h"
#include "../model/InstrumentTracks.h"
#include "../model/SongModel.h"
#include "../model/VocalStyles.h"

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

void TrackHeader::SourceSwitch::setDestination (bool audio, const juce::String& trackName)
{
    setTitle ("Switch " + trackName + (audio ? " to audio input" : " to instrument"));
    if (toAudio != audio)
    {
        toAudio = audio;
        repaint();
    }
}

void TrackHeader::SourceSwitch::paintButton (juce::Graphics& g, bool over, bool down)
{
    getLookAndFeel().drawButtonBackground (g, *this, findColour (buttonColourId), over, down);
    g.setColour (findColour (textColourOffId).withMultipliedAlpha (isEnabled() ? 1.0f : 0.4f));
    drawTrackIcon (g, toAudio ? TrackIcon::Audio : TrackIcon::Instrument, getLocalBounds().getCentre().toFloat());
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
    name.setTooltip ("Double-click to rename, drag up or down to reorder");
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
    name.addMouseListener (this, false);   // the track name also opens the row menu on right-click
    source.onClick = [this] { selectTrack(); showTrackMenu (&source); };
    convert.onClick = [this]
    {
        const auto last = InstrumentUi::lastPreset ? InstrumentUi::lastPreset() : InstrumentPresets::defaultIndex();
        chooseInstrument (instrumentName().isEmpty() ? last : InstrumentTracks::kNoInstrument);
    };
    addAndMakeVisible (source);
    addAndMakeVisible (convert);

    input.setTextWhenNoChoicesAvailable ("No input channels");
    input.onChange = [this]
    {
        const auto id = input.getSelectedId();
        if (id <= 0 || ! input.isItemEnabled (id)) return;
        if (sourceLocked())
        {
            refreshInputSelection();
            return;
        }
        const auto channel = (id - 1) / 2;
        const auto stereo = id % 2 == 0;
        auto& p = params();
        if (instrumentName().isNotEmpty())
        {
            if (song)   // straight to the new input: not by way of the old one, which may be armed elsewhere
            {
                p.inputChannel.store (channel);
                p.stereoInput.store (stereo);
            }
            chooseInstrument (InstrumentTracks::kNoInstrument);
            if (instrumentName().isNotEmpty()) return;
        }
        if (channel == p.inputChannel.load() && stereo == p.stereoInput.load()) return;
        if (song)
            engine.setSongTrackInput (track, channel, stereo);
        else
            engine.chooseTrackInput (track, channel, stereo);   // a free input starts monitoring; the board follows its only track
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
    monitor.setTooltip (song ? "Hear the live input through LoopMind. The mixer's Live FX switch controls its effects."
                             : "Hear the live input through LoopMind (with the Input FX on the board's input).");
    mute.setTooltip ("Mute");
    solo.setTooltip ("Solo");
    more.setTooltip (song ? "Edit FX, input and output, rename, delete (or right-click the track)"
                          : "Input and output, instruments, duplicate, delete (or right-click the track)");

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
    fxButton.setTitle ("Track FX " + juce::String (track + 1));
    fxButton.setColour (juce::TextButton::buttonOnColourId, Palette::accent.darker (0.4f));
    fxButton.onClick = [this]
    {
        if (! song) selectTrack();
        if (onEditFx) onEditFx();
    };
    for (auto* b : std::initializer_list<juce::Button*> { &monitor, &solo, &mute })
        addAndMakeVisible (b);
    if (! song)
    {
        vox.setTitle ("Vocal FX " + juce::String (track + 1));
        vox.setColour (juce::TextButton::buttonOnColourId, Palette::accent.darker (0.4f));
        vox.onClick = [this]
        {
            selectTrack();
            switchVocals (! engine.trackParams (track).vocalFx.load());
        };
        vox.onMenu = [this]
        {
            selectTrack();
            vocalMenu().showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&vox));
        };
        addAndMakeVisible (vox);
    }
    if (song)
    {
        monitor.setTooltip ("Hear this track's live input while it is armed or selected in Multitrack");
        solo.setTooltip ("Solo within Multitrack");
        more.setTooltip ("Rename, delete, input and output (or right-click the track)");
        arm.setColour (juce::TextButton::buttonColourId, Palette::recording.withAlpha (0.10f));
        arm.setColour (juce::TextButton::textColourOffId, Palette::recording);
        arm.setColour (juce::TextButton::buttonOnColourId, Palette::recording);
        arm.setColour (juce::TextButton::textColourOnId, Palette::background);
        arm.onClick = [this]
        {
            if (onToggleArm && ! sourceLocked())
                onToggleArm();
            refresh();   // arm state changes independently of the selected lane
        };
        addAndMakeVisible (arm);
    }
    addAndMakeVisible (fxButton);
    addAndMakeVisible (more);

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
    {
        c->setWantsKeyboardFocus (false);
        if (auto* button = dynamic_cast<juce::Button*> (c))
        {
            button->setComponentID ("compact-control");
            button->setMouseClickGrabsKeyboardFocus (false);
        }
    }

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
    populateInputSelector (input, inputNames, activeInputChannels);
}

juce::String TrackHeader::lastPresetName()
{
    const auto last = InstrumentUi::lastPreset ? InstrumentUi::lastPreset() : InstrumentPresets::defaultIndex();
    return InstrumentPresets::get (last).name;
}

juce::String TrackHeader::instrumentName() const
{
    if (song)
        return songInstrumentName ? songInstrumentName() : juce::String();
    return InstrumentTracks::describe (engine, track);
}

bool TrackHeader::sourceLocked() const
{
    if (song)
    {
        const auto take = engine.songRecordStatus();
        return take.active || take.requested;
    }
    return InstrumentTracks::takeRunning (engine, track);
}

void TrackHeader::chooseInstrument (int preset)
{
    if (sourceLocked()) return;   // recording may have started while a menu was open
    if (song)
    {
        if (onSongInstrument) onSongInstrument (preset);
        refresh();
        return;
    }
    if (! InstrumentSlotView::choose (engine, project, track, preset))
    {
        refreshInputSelection();
        return;
    }
    // back to an audio input: chooseSlot has set its MON (never one the player had off)
    refresh();
    if (onEdited) onEdited();
    if (onVocalsChanged) onVocalsChanged();
    if (preset >= 0)
        selectTrack();  // The keyboard follows the selected instrument track.
}

void TrackHeader::vocalsEdited()
{
    refresh();
    if (onVocalsChanged) onVocalsChanged();
    if (onEdited) onEdited();
}

void TrackHeader::switchVocals (bool on)
{
    // a take keeps the source it started with
    if (! sourceLocked())
    {
        if (song)
        {
            if (on == isVocalChain (project.songTracks[(size_t) track].fx))
                return;   // (its usual effects stay as they are)
            project.songTracks[(size_t) track].fx = on ? vocalChain() : trackChain();
            project.applyFxStack (engine, MixerStripKind::SongTrack, track);
        }
        else
            project.setVocalFx (engine, track, on);
    }
    vocalsEdited();
}

void TrackHeader::chooseVocalStyle (const VocalStyle& style)
{
    if (sourceLocked())
        return;
    if (song)
    {
        project.songTracks[(size_t) track].fx = style.stack;
        project.applyFxStack (engine, MixerStripKind::SongTrack, track);
    }
    else
    {
        project.setVocalStack (engine, track, style.stack, style.name);
        engine.clearVocoderKeys (track);   // the sound as it came, its own chord too
    }
    vocalsEdited();
}

juce::PopupMenu TrackHeader::vocalMenu()
{
    juce::PopupMenu menu;
    const juce::Component::SafePointer<TrackHeader> safe (this);
    const bool on = song ? isVocalChain (project.songTracks[(size_t) track].fx) : engine.recordsVocals (track);
    const auto& now = song ? project.songTracks[(size_t) track].fx : project.vocalFx[(size_t) track];
    const bool enabled = ! sourceLocked() && (song || instrumentName().isEmpty());
    menu.addItem (song ? "Off (the track's usual effects)" : "Off", enabled, ! on, [safe]
    {
        if (safe != nullptr) safe->switchVocals (false);
    });
    menu.addSeparator();
    for (const auto& style : VocalStyles::all())
        menu.addItem (style.name, enabled, on && now == style.stack, [safe, &style]
        {
            if (safe != nullptr) safe->chooseVocalStyle (style);
        });
    if (! song && on)
    {
        const auto& original = VocalStyles::original (project.vocalStyle[(size_t) track].toRawUTF8(), now);
        menu.addSeparator();
        menu.addItem (juce::String ("Reset to the original ") + original.name, enabled, false, [safe, &original]
        {
            if (safe != nullptr) safe->chooseVocalStyle (original);
        });
    }
    menu.addSeparator();
    menu.addItem (juce::String::fromUTF8 ("Edit vocal FX\xe2\x80\xa6"), on, false, [safe]
    {
        if (safe == nullptr) return;
        if (safe->song) { if (safe->onEditFx) safe->onEditFx(); }
        else if (safe->onEditVocals) safe->onEditVocals();
    });
    return menu;
}

void TrackHeader::showInstrumentPanel()
{
    if (song || sourceLocked() || engine.getTrackInstrument (track) == nullptr)
        return;
    const juce::Component::SafePointer<TrackHeader> safe (this);
    InstrumentPanel::show (engine, project, track, source, [safe] { if (safe != nullptr && safe->onEdited) safe->onEdited(); });
}

void TrackHeader::refreshInputSelection()
{
    if (const auto instrument = instrumentName(); instrument.isNotEmpty())
    {
        const auto label = song || InstrumentTracks::isSlotOn (engine, track) ? instrument : "Off: " + instrument;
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

    const auto instrument = instrumentName().isNotEmpty();
    const bool overridden = ! song && ! project.playbackFx[(size_t) track].empty();
    const auto effects = song ? (track < (int) project.songTracks.size() ? fxActiveCount (project.songTracks[(size_t) track].fx) : 0)
                              : fxActiveCount (project.playbackFx[(size_t) track]);
    fxButton.setButtonText (effects == 0 ? juce::String ("FX") : "FX " + juce::String (effects));
    fxButton.setToggleState (overridden, juce::dontSendNotification);
    fxButton.setTooltip ((song ? "Edit effects for " : "Edit loop playback effects for ") + storedName());

    const auto locked = sourceLocked();
    const auto channel = tp.inputChannel.load();
    const auto stereo = tp.stereoInput.load();
    auto label = input.getText();
    if (! instrument && channel >= 0 && channel < kMaxDeviceChannels)
    {
        label = "In " + juce::String (channel + 1);
        if (stereo) label << "/" << juce::String (channel + 2);
        if (! inputRouteAvailable (inputNames, activeInputChannels, channel, stereo))
            label << " off";
    }
    source.setButtonText (label);
    source.setEnabled (! locked);
    source.setTitle ("Choose source for " + storedName());
    const auto lockHint = juce::String ("Stop recording before changing the source");
    source.setTooltip (locked ? lockHint : input.getText() + ". Choose a channel or instrument.");
    convert.setEnabled (! locked);
    convert.setDestination (instrument, storedName());
    convert.setTooltip (locked ? lockHint
                        : instrument ? "Switch to audio input (" + inputRouteLabel (inputNames, activeInputChannels, channel, stereo) + ") and keep all clips"
                                     : "Switch to instrument (" + lastPresetName() + ") and keep all clips");
    if (song)
    {
        const auto take = engine.songRecordStatus (track);
        const bool armed = isArmed && isArmed();
        const bool live = take.active || take.requested;
        arm.setToggleState (armed || live, juce::dontSendNotification);
        arm.setEnabled (! locked);
        arm.setTitle (take.active ? "Recording " + storedName()
                                  : (armed ? "Disarm " : "Arm ") + storedName() + " for recording");
        arm.setTooltip (locked ? "Stop recording to change the armed tracks"
                               : armed ? "Disarm this track" : "Arm this track for Multitrack recording");
    }

    else
    {
        vox.setToggleState (engine.recordsVocals (track), juce::dontSendNotification);
        vox.setEnabled (! locked && ! instrument);
        vox.setTooltip (instrument ? "Vocal FX are for an audio input"
                        : locked ? "Stop recording before changing the vocal FX"
                                 : "Vocal FX: hear and record this track's input through its own vocal chain instead of the Input FX. "
                                   "Right-click for the vocoder and other styles.");
    }

    if (name.getText() != storedName() && ! name.isBeingEdited())
        name.setText (storedName(), juce::dontSendNotification);
    name.setTooltip (name.getText() + " (double-click to rename)");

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
    g.setColour (Palette::textQuiet);
    g.setFont (uiFont (Type::caption));
    g.drawText ("VOL", volume.getBounds().withX (10).withWidth (25), juce::Justification::centredLeft);
    if (! song)   // its slot: the number the board's switches and a keyboard's track buttons use
        g.drawText (juce::String (track + 1), 10, name.getY(), 18, name.getHeight(), juce::Justification::centredLeft);
    g.drawText ("PAN", pan.getBounds().translated (-26, 0).withWidth (26), juce::Justification::centred);
}

void TrackHeader::selectTrack()
{
    if (song)
    {
        if (onSelect) onSelect();
    }
    else
    {
        Command c;
        c.type = Command::Type::Select;
        c.track = track;
        c.scene = engine.transport().selectedScene.load();
        engine.post (c);
    }
}

void TrackHeader::mouseDown (const juce::MouseEvent& e)
{
    selectTrack();
    if (e.mods.isPopupMenu())
        showTrackMenu (nullptr);
}

void TrackHeader::mouseDrag (const juce::MouseEvent& e)
{
    if (onDragRow == nullptr || e.mods.isPopupMenu() || name.isBeingEdited())
        return;
    draggingRow = draggingRow || std::abs (e.getDistanceFromDragStartY()) > 6;
    if (draggingRow)
        onDragRow (e.getEventRelativeTo (getParentComponent()).getPosition(), false);
}

void TrackHeader::mouseUp (const juce::MouseEvent& e)
{
    if (! std::exchange (draggingRow, false) || onDragRow == nullptr)
        return;
    onDragRow (e.getEventRelativeTo (getParentComponent()).getPosition(), true);
}

void TrackHeader::addInstrumentTrack()
{
    trackMenuChosen (5, InstrumentUi::lastPreset ? InstrumentUi::lastPreset() : InstrumentPresets::defaultIndex());
}

juce::PopupMenu TrackHeader::sourceMenu()
{
    juce::PopupMenu menu, change;
    const auto sound = instrumentName();
    if (song)
    {
        // Song records a built-in instrument directly. Plugin slots belong to Looper tracks.
        using Category = InstrumentTracks::PickerCategory;
        for (int c = 0; c < (int) Category::Plugins; ++c)
        {
            const auto group = (Category) c;
            if (group == Category::Vocoder)
                continue;   // (a lane's vocoder is a vocal style)
            change.addSectionHeader (InstrumentTracks::pickerCategoryName (group));
            for (auto preset : InstrumentTracks::presetsIn (group))
            {
                const auto label = juce::String::fromUTF8 (InstrumentPresets::get (preset).name);
                change.addItem (kChangeBase + preset, label, true, sound == label);
            }
        }
    }
    else
    {
        const auto* inst = engine.getTrackInstrument (track);
        InstrumentUi::addPresetItems (change, kChangeBase, inst != nullptr && ! inst->isPlugin() ? inst->getPresetIndex() : -1);
        change.addSectionHeader ("Vocoder (sing and play)");
        const auto now = InstrumentTracks::vocoderChoice (engine, project, track);
        for (const auto choice : InstrumentTracks::vocoderChoices())
            change.addItem (InstrumentTracks::soundName (choice), true, now == choice, [safe = juce::Component::SafePointer<TrackHeader> (this), choice]
            {
                if (safe != nullptr) safe->chooseInstrument (choice);
            });
    }

    if (sound.isEmpty())
        menu.addItem (kMakeInstrumentItem, "Use " + lastPresetName() + " on this track");
    else
    {
        if (! song) menu.addItem (3, "Instrument sound and knobs...");
        const auto& tp = params();
        menu.addItem (4, "Back to " + inputRouteLabel (inputNames, activeInputChannels, tp.inputChannel.load(), tp.stereoInput.load()));
    }
    menu.addSubMenu (sound.isEmpty() ? "Choose instrument" : "Change instrument", change);
    menu.addSeparator();
    addComboItems (menu, input, kInputBase);
    return menu;
}

juce::PopupMenu TrackHeader::trackMenu()
{
    juce::PopupMenu menu, outputs;
    addComboItems (outputs, output, kOutputBase);
    menu.addSectionHeader (storedName());
    menu.addItem (2, song ? "Edit FX" : "Edit playback FX");
    if (song)
        menu.addItem (8, juce::String::fromUTF8 ("Rename\xe2\x80\xa6"));
    menu.addSubMenu ("Vocal FX", vocalMenu(), ! sourceLocked() && (song || instrumentName().isEmpty()));
    menu.addSubMenu ("Source: " + input.getText().replace ("  ", " "), sourceMenu(), ! sourceLocked());
    menu.addSubMenu ("Output: " + output.getText(), outputs, outputs.getNumItems() > 0);
    menu.addSeparator();
    if (song)
    {
        menu.addItem (9, "Delete track");
        return menu;
    }

    const bool canAdd = ! engine.trackSlots().full();
    juce::PopupMenu add;
    menu.addItem (1, "Duplicate track (same settings, no clips)", canAdd);
    menu.addItem (5, "Add a new instrument track (" + lastPresetName() + ")", canAdd);
    InstrumentUi::addPresetItems (add, kAddBase);
    menu.addSubMenu ("Add a new instrument track with...", add, canAdd);
    menu.addSeparator();
    const juce::Component::SafePointer<TrackHeader> safe (this);
    menu.addItem ("Delete track", engine.trackSlots().number() > 1, false, [safe]
    {
        if (safe != nullptr && safe->onDelete) safe->onDelete();
    });
    return menu;
}

void TrackHeader::showTrackMenu (juce::Component* target)
{
    const auto last = InstrumentUi::lastPreset ? InstrumentUi::lastPreset() : InstrumentPresets::defaultIndex();
    const juce::Component::SafePointer<TrackHeader> safe (this);
    auto options = juce::PopupMenu::Options();
    if (target != nullptr)
        options = options.withTargetComponent (target);
    auto menu = target == &source ? sourceMenu() : trackMenu();
    menu.showMenuAsync (options, [safe, last] (int result)
    {
        if (safe != nullptr && result != 0)
            safe->trackMenuChosen (result, last);
    });
}

void TrackHeader::trackMenuChosen (int result, int last)
{
    if (result == 1 && onDuplicate)
        onDuplicate();
    if (result == 2 && fxButton.onClick)
        fxButton.onClick();
    if (result == 3)
        showInstrumentPanel();
    if (result == 4)
        chooseInstrument (InstrumentTracks::kNoInstrument);
    if (result == kMakeInstrumentItem)
        chooseInstrument (last);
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
    if (getWidth() <= 0 || getHeight() <= 0) return;

    auto area = getLocalBounds().reduced (10, 6);
    const int row = juce::jlimit (21, 28, (area.getHeight() - 6) / 4);
    auto title = area.removeFromTop (row);
    more.setBounds (title.removeFromRight (28));
    title.removeFromRight (4);
    name.setBounds (song ? title : title.withTrimmedLeft (track < 9 ? 11 : 18));

    auto inputRow = area.removeFromTop (row);
    convert.setBounds (inputRow.removeFromRight (30).reduced (0, 1));
    inputRow.removeFromRight (5);
    source.setBounds (inputRow.reduced (0, 1));
    area.removeFromTop (3);

    auto switches = area.removeFromTop (row).withHeight (kToggleHeight);
    // the three-letter MON and VOX are wider than S, M, R and FX
    constexpr int gap = 4, wider = 10;
    const int unit = (switches.getWidth() - 4 * gap - (song ? 1 : 2) * wider) / 5;
    monitor.setBounds (switches.removeFromLeft (unit + wider));
    for (auto* button : std::initializer_list<juce::TextButton*> { &solo, &mute, song ? &arm : &vox, &fxButton })
    {
        switches.removeFromLeft (gap);
        button->setBounds (button == &fxButton ? switches : switches.removeFromLeft (button == &vox ? unit + wider : unit));
    }
    area.removeFromTop (3);

    auto mix = area.removeFromTop (juce::jmin (28, area.getHeight()));
    pan.setBounds (mix.removeFromRight (26));
    mix.removeFromRight (26);  // PAN label
    mix.removeFromLeft (26);  // VOL label
    volume.setBounds (mix);
}
} // namespace lm
