#include "TrackHeader.h"
#include "LoopMindLookAndFeel.h"
#include "InputSelector.h"
#include "VolumeSlider.h"
#include "InstrumentPanel.h"
#include "../model/InstrumentTracks.h"

namespace lm
{
TrackHeader::TrackHeader (Engine& e, ProjectInfo& info, int trackIndex)
    : engine (e), project (info), track (trackIndex)
{
    name.setText (project.trackNames[(size_t) track], juce::dontSendNotification);
    name.setFont (uiFont (19.0f, true));
    name.setEditable (false, true, false);
    name.setTooltip ("Double-click to rename");
    name.onTextChange = [this]
    {
        project.trackNames[(size_t) track] = name.getText();
        if (onEdited) onEdited();
    };
    addAndMakeVisible (name);
    fxSummary.setFont (uiFont (11.0f));
    fxSummary.setColour (juce::Label::textColourId, Palette::textDim);
    fxSummary.setInterceptsMouseClicks (false, false);   // a click on an instrument line opens its panel
    addAndMakeVisible (fxSummary);

    auto& tp = engine.trackParams (track);

    input.setTooltip ("What this track records: an input channel (or pair), or a built-in instrument played from a MIDI keyboard");
    input.setTextWhenNoChoicesAvailable ("No input channels");
    input.onChange = [this]
    {
        const auto id = input.getSelectedId();
        if (! input.isItemEnabled (id)) return;
        if (id >= kInstrumentItemBase)
        {
            chooseInstrument (id - kInstrumentItemBase);
            return;
        }
        if (engine.getTrackInstrument (track) != nullptr)
        {
            InstrumentTracks::clearInstrument (engine, track);
            project.trackMidiInputs[(size_t) track].clear();
            engine.trackParams (track).inputChannel.store (-1);   // force the store below
        }
        const auto channel = (id - 1) / 2;
        const auto stereo = id % 2 == 0;
        auto& p = engine.trackParams (track);
        if (channel == p.inputChannel.load() && stereo == p.stereoInput.load()) return;
        p.inputChannel.store (channel);
        p.stereoInput.store (stereo);
        if (onInputChosen) onInputChosen (channel, stereo);
        if (onEdited) onEdited();
    };
    output.setTooltip ("Output pair");
    output.onChange = [this]
    {
        const auto id = output.getSelectedId();
        if (id <= 0) return;
        auto& params = engine.trackParams (track);
        if (id <= kMixerOutputCount)
        {
            params.outputChannel.store ((id - 1) * 2);
            params.outputBus.store (kMixerHardware);
        }
        else
        {
            params.outputBus.store (id - kMixerOutputCount - 1);
        }
        if (onEdited) onEdited();
    };
    addAndMakeVisible (input);
    addAndMakeVisible (output);

    styleToggle (monitor, Palette::accent);
    styleToggle (replayFx, Palette::accent);
    styleToggle (mute, Palette::overdubbing);
    styleToggle (solo, Palette::stopped.darker (0.45f));
    monitor.setTooltip ("Hear the live input through LoopMind. The mixer's Live FX switch controls its effects.");
    fx.setComponentID ("compact-control");
    fx.setTitle ("Edit track effects");
    fx.setTooltip ("Open this track's FX stack in the mixer");
    replayFx.setTooltip ("Apply this track's FX on loop playback. Turn off to hear the dry recording.");

    monitor.onClick = [this] { engine.trackParams (track).monitor.store (monitor.getToggleState()); };
    fx.onClick = [this] { if (onEditFx) onEditFx(); };
    replayFx.onClick = [this]
    {
        engine.trackParams (track).replayFx.store (replayFx.getToggleState());
        if (onEdited) onEdited();
    };
    mute.onClick = [this] { engine.trackParams (track).mute.store (mute.getToggleState()); };
    solo.onClick = [this] { engine.trackParams (track).solo.store (solo.getToggleState()); };
    for (auto* b : { &monitor, &fx, &replayFx, &mute, &solo })
        addAndMakeVisible (b);

    configureTrackVolumeSlider (volume);
    volume.setPopupDisplayEnabled (true, false, nullptr);
    volume.setValue (VolumeLaw::gainToFader (tp.volume.load()), juce::dontSendNotification);
    volume.setTooltip ("Volume: 0 dB in the middle, up to +12 dB (double-click for 0 dB)");
    volume.onValueChange = [this] { engine.trackParams (track).volume.store (VolumeLaw::faderToGain (volume.getValue())); };
    addAndMakeVisible (volume);

    pan.setRange (-1.0, 1.0);
    pan.setValue (tp.pan.load(), juce::dontSendNotification);
    pan.setDoubleClickReturnValue (true, 0.0);
    pan.setTooltip ("Pan (double-click to centre)");
    pan.onValueChange = [this] { engine.trackParams (track).pan.store ((float) pan.getValue()); };
    addAndMakeVisible (pan);

    for (auto* c : getChildren())
        c->setWantsKeyboardFocus (false);

    refresh();
}

void TrackHeader::styleToggle (juce::TextButton& b, juce::Colour onColour)
{
    b.setComponentID ("compact-control");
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
    InstrumentUi::addPresetItems (input, kInstrumentItemBase);
}

void TrackHeader::chooseInstrument (int preset)
{
    if (preset >= InstrumentUi::kPluginItemOffset)
    {
        // a plugin instrument (src/plugins) in the same instrument-track slot
        if (InstrumentUi::choosePlugin && InstrumentUi::choosePlugin (engine, project, track, preset - InstrumentUi::kPluginItemOffset))
        {
            refresh();
            if (onEdited) onEdited();
        }
        else
            refreshInputSelection();
        return;
    }
    const bool wasAudio = engine.getTrackInstrument (track) == nullptr;
    InstrumentTracks::setInstrument (engine, project, track, preset, nullptr, wasAudio);
    if (InstrumentUi::presetChosen) InstrumentUi::presetChosen (preset);
    refresh();
    if (onEdited) onEdited();
    showInstrumentPanel();
}

void TrackHeader::showInstrumentPanel()
{
    if (engine.getTrackInstrument (track) == nullptr)
        return;
    const juce::Component::SafePointer<TrackHeader> safe (this);
    InstrumentPanel::show (engine, project, track, input, [safe] { if (safe != nullptr && safe->onEdited) safe->onEdited(); });
}

void TrackHeader::refreshInputSelection()
{
    if (const auto* instrument = engine.getTrackInstrument (track))
    {
        if (instrument->isPlugin())
        {
            const auto label = juce::String::fromUTF8 (instrument->displayName());
            if (input.getText() != label)
                input.setText (label, juce::dontSendNotification);
            return;
        }
        const auto id = kInstrumentItemBase + instrument->getPresetIndex();
        if (input.getSelectedId() != id)
            input.setSelectedId (id, juce::dontSendNotification);
        return;
    }
    const auto& params = engine.trackParams (track);
    const auto channel = params.inputChannel.load();
    const auto stereo = params.stereoInput.load();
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
    const auto& tp = engine.trackParams (track);
    // the stored chain (the board's live switches show in the FX panel)
    const auto effects = fxActiveCount (project.trackFxForScene (track, engine.transport().selectedScene.load()));
    auto summary = effects == 0 ? juce::String ("Dry (all effects off)")
                                : juce::String (effects) + (effects == 1 ? " effect on" : " effects on");
    if (const auto instrument = InstrumentTracks::describe (engine, track); instrument.isNotEmpty())
        summary = juce::String::fromUTF8 ("\xe2\x99\xaa ") + instrument + juce::String::fromUTF8 (" \xc2\xb7 ") + summary
                  + juce::String::fromUTF8 ("  \xe2\x96\xb8 sound");
    fxSummary.setText (summary, juce::dontSendNotification);
    fxSummary.setColour (juce::Label::textColourId, engine.getTrackInstrument (track) != nullptr ? Palette::text : Palette::textDim);

    if (name.getText() != project.trackNames[(size_t) track] && ! name.isBeingEdited())
        name.setText (project.trackNames[(size_t) track], juce::dontSendNotification);

    refreshInputSelection();
    if (busNames != project.busNames)
        rebuildOutputCombo();
    const auto bus = tp.outputBus.load();
    const auto outId = bus == kMixerHardware ? tp.outputChannel.load() / 2 + 1 : kMixerOutputCount + bus + 1;
    if (output.getSelectedId() != outId)
        output.setSelectedId (outId, juce::dontSendNotification);

    monitor.setToggleState (tp.monitor.load(), juce::dontSendNotification);
    replayFx.setToggleState (tp.replayFx.load(), juce::dontSendNotification);
    mute.setToggleState (tp.mute.load(), juce::dontSendNotification);
    solo.setToggleState (tp.solo.load(), juce::dontSendNotification);

    if (const auto position = VolumeLaw::gainToFader (tp.volume.load());
        ! volume.isMouseButtonDown() && std::abs (volume.getValue() - position) > 1.0e-4)
        volume.setValue (position, juce::dontSendNotification);
    if (! pan.isMouseButtonDown() && std::abs (pan.getValue() - tp.pan.load()) > 1.0e-4)
        pan.setValue (tp.pan.load(), juce::dontSendNotification);

    repaint();
}

void TrackHeader::paint (juce::Graphics& g)
{
    const auto selectedTrack = engine.transport().selectedTrack.load();
    const auto r = getLocalBounds().toFloat().reduced (3.0f);
    g.setColour (selectedTrack == track ? Palette::panelLight : Palette::panel);
    g.fillRoundedRectangle (r, 8.0f);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (r, 8.0f, 1.0f);
    g.setColour (Palette::track (track));
    g.fillRoundedRectangle (r.withWidth (3.0f).reduced (0.0f, 7.0f), 1.5f);
}

void TrackHeader::mouseDown (const juce::MouseEvent& e)
{
    Command c;
    c.type = Command::Type::Select;
    c.track = track;
    c.scene = engine.transport().selectedScene.load();
    engine.post (c);

    const auto* instrument = engine.getTrackInstrument (track);
    if (! e.mods.isPopupMenu())
    {
        if (instrument != nullptr && fxSummary.getBounds().contains (e.getPosition()))
            showInstrumentPanel();
        return;
    }
    const bool canAdd = engine.transport().numTracks.load() < kMaxTracks;
    juce::PopupMenu menu;
    menu.addSectionHeader (project.trackNames[(size_t) track]);
    menu.addItem (1, "Duplicate track (same FX and settings, no clips)", canAdd);
    menu.addItem (2, "Edit FX");
    menu.addSeparator();
    if (instrument != nullptr)
    {
        menu.addItem (3, "Instrument sound and knobs...");
        menu.addItem (4, "Back to an audio input");
    }
    juce::PopupMenu change, add;
    InstrumentUi::addPresetItems (change, kChangeBase, instrument != nullptr && ! instrument->isPlugin() ? instrument->getPresetIndex() : -1);
    menu.addSubMenu (instrument != nullptr ? "Change instrument" : "Play an instrument on this track", change);
    const auto last = InstrumentUi::lastPreset ? InstrumentUi::lastPreset() : InstrumentPresets::defaultIndex();
    menu.addItem (5, "New instrument track (" + juce::String (InstrumentPresets::get (last).name) + ")", canAdd);
    InstrumentUi::addPresetItems (add, kAddBase);
    menu.addSubMenu ("New instrument track with...", add, canAdd);
    const juce::Component::SafePointer<TrackHeader> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this), [safe, last] (int result)
    {
        if (safe == nullptr)
            return;
        if (result == 1 && safe->onDuplicate)
            safe->onDuplicate();
        if (result == 2 && safe->onEditFx)
            safe->onEditFx();
        if (result == 3)
            safe->showInstrumentPanel();
        if (result == 4)
        {
            InstrumentTracks::clearInstrument (safe->engine, safe->track);
            safe->project.trackMidiInputs[(size_t) safe->track].clear();
            safe->refresh();
            if (safe->onEdited) safe->onEdited();
        }
        if (result >= kChangeBase && result < kAddBase)
            safe->chooseInstrument (result - kChangeBase);
        if (result == 5 || result >= kAddBase)
        {
            const auto chosen = result == 5 ? last : result - kAddBase;
            const bool plugin = chosen >= InstrumentUi::kPluginItemOffset;
            const auto preset = plugin ? InstrumentPresets::defaultIndex() : chosen;
            int created = -1;
            juce::String error;
            if (! InstrumentTracks::addInstrumentTrack (safe->engine, safe->project, preset, created, error))
            {
                if (InstrumentUi::showMessage) InstrumentUi::showMessage (error);
                return;
            }
            if (plugin)
            {
                // the new track plays the plugin instead of the built-in sound
                if (InstrumentUi::choosePlugin)
                    InstrumentUi::choosePlugin (safe->engine, safe->project, created, chosen - InstrumentUi::kPluginItemOffset);
                if (safe->onEdited) safe->onEdited();
                return;
            }
            if (InstrumentUi::presetChosen) InstrumentUi::presetChosen (preset);
            if (InstrumentUi::showMessage)
                InstrumentUi::showMessage ("Track " + juce::String (created + 1) + " plays " + InstrumentPresets::get (preset).name
                                           + " - arm it and play the keyboard");
            if (safe->onEdited) safe->onEdited();
        }
    });
}

void TrackHeader::resized()
{
    auto r = getLocalBounds().reduced (11, 6);
    name.setBounds (r.removeFromTop (23));
    fxSummary.setBounds (r.removeFromTop (14));

    auto buttons = r.removeFromTop (22);
    replayFx.setBounds (buttons.removeFromRight (juce::jmax (68, buttons.getWidth() / 3)).reduced (1, 0));
    monitor.setBounds (buttons.removeFromLeft (buttons.getWidth() / 3).reduced (1, 0));
    fx.setBounds (buttons.removeFromRight (buttons.getWidth() * 2 / 5).reduced (1, 0));
    mute.setBounds (buttons.removeFromLeft (buttons.getWidth() / 2).reduced (1, 0));
    solo.setBounds (buttons.reduced (1, 0));

    r.removeFromTop (2);
    auto channels = r.removeFromTop (20);
    input.setBounds (channels.removeFromLeft (channels.getWidth() * 3 / 5).reduced (1, 0));
    output.setBounds (channels.reduced (1, 0));

    r.removeFromTop (1);
    auto levels = r.removeFromTop (juce::jmin (25, r.getHeight()));
    pan.setBounds (levels.removeFromRight (27));
    volume.setBounds (levels);
}
} // namespace lm
