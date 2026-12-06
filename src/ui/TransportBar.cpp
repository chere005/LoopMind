#include "TransportBar.h"
#include "LoopMindLookAndFeel.h"
#include "PerformanceLabels.h"
#include "LoopMindAssets.h"

namespace lm
{
namespace
{
struct RecordingPreset
{
    const char* name;
    LoopMode mode;
    int beats, beatUnit, countIn;
};

constexpr RecordingPreset recordingPresets[] {
    { "4/4 Straight", LoopMode::Tempo, 4, 4, 0 },
    { "4/4 with One-Bar Count-In", LoopMode::Tempo, 4, 4, 1 },
    { "3/4 Waltz", LoopMode::Tempo, 3, 4, 0 },
    { "6/8", LoopMode::Tempo, 6, 8, 0 },
    { "7/8", LoopMode::Tempo, 7, 8, 0 },
    { "Free Loop", LoopMode::Free, 4, 4, 0 },
};
}

TransportBar::TransportBar (Engine& e) : engine (e)
{
    mark = juce::Drawable::createFromImageData (LoopMindAssets::logo_svg, LoopMindAssets::logo_svgSize);
    brand.setTitle ("About LoopMind");
    brand.setTooltip ("About LoopMind");
    brand.setButtonText ({});
    brand.onClick = [this] { if (onAbout) onAbout(); };

    play.setComponentID ("transport-play");
    play.onClick = [this]
    {
        post (engine.transport().running.load() ? Command::Type::StopAll : Command::Type::TransportPlay);
    };
    record.onClick = [this] { engine.postAction (Action::Cycle); };
    record.setColour (juce::TextButton::buttonColourId, Palette::recording.darker (0.73f));
    record.setTooltip (juce::String::fromUTF8 ("Record, close, then mute / unmute the loop in the selected cell (Space or A–D on the FBV). "
                                               "Press mode OVERDUB: overdub instead of mute; the clip's right-click menu always overdubs"));

    tempo.setRange (20.0, 400.0, 0.01);
    tempo.setNumDecimalPlacesToDisplay (1);
    tempo.setTextBoxStyle (juce::Slider::TextBoxLeft, false, 55, 27);
    tempo.setTooltip ("Tempo in BPM");
    tempo.onValueChange = [this] { post (Command::Type::SetTempo, 0, tempo.getValue()); };

    tap.onClick = [this] { engine.postAction (Action::TapTempo); };
    timeSig.setTooltip ("Metronome settings, accents and routing");
    timeSig.onClick = [this] { if (onMetronome) onMetronome(); };
    presets.setTitle ("Recording presets");
    presets.setTooltip ("Recording presets");
    presets.onClick = [this] { showPresets(); };
    metronome.setTooltip ("Start or mute the click (C)");
    metronome.setColour (juce::TextButton::buttonOnColourId, Palette::playing.darker (0.75f));
    metronome.onClick = [this] { engine.postAction (Action::ToggleMetronome); };

    inputMonitor.setRange (0.0, 1.0);
    inputMonitor.setTooltip ("Live input monitoring volume");
    inputMonitor.onValueChange = [this]
    {
        engine.setInputMonitorLevel ((float) inputMonitor.getValue());
        if (onInputMonitorLevelChanged) onInputMonitorLevelChanged ((float) inputMonitor.getValue());
    };
    inputMonitorLabel.setFont (uiFont (13.0f, true));
    inputMonitorLabel.setColour (juce::Label::textColourId, Palette::textDim);
    inputMonitorLabel.setTooltip (inputMonitor.getTooltip());

    countIn.addItem ("No count-in", 1);
    countIn.addItem ("Count-in 1 bar", 2);
    countIn.addItem ("Count-in 2 bars", 3);
    countIn.addItem ("Count-in 3 bars", 4);
    countIn.addItem ("Count-in 4 bars", 5);
    countIn.onChange = [this] { post (Command::Type::SetCountIn, countIn.getSelectedId() - 1); };

    quantize.addItem ("Quantize off", 1);
    quantize.addItem ("Quantize beat", 2);
    quantize.addItem ("Quantize bar", 3);
    quantize.addItem ("Quantize loop", 4);
    quantize.onChange = [this] { post (Command::Type::SetQuantize, quantize.getSelectedId() - 1); };

    modeButton.setTooltip ("Toggle between Tempo (whole bars) and Free (the first loop sets the tempo)");
    modeButton.onClick = [this]
    {
        const bool free = engine.transport().mode.load() == (int) LoopMode::Free;
        post (Command::Type::SetMode, (int) (free ? LoopMode::Tempo : LoopMode::Free));
    };

    freeBars.addItem ("First loop: auto bars", 1);
    for (int b : { 1, 2, 4, 8 })
        freeBars.addItem ("First loop: " + juce::String (b) + (b == 1 ? " bar" : " bars"), b + 1);
    freeBars.onChange = [this] { post (Command::Type::SetFreeBars, freeBars.getSelectedId() - 1); };

    sceneLoop.setFont (uiFont (14.0f, true));
    sceneLoop.setJustificationType (juce::Justification::centredLeft);
    sceneLoop.setTooltip ("Each scene has its own loop: its first recording sets the length and tempo; "
                          "later recordings start on the press and close on a loop boundary");

    position.setFont (monoFont (23.0f));
    position.setJustificationType (juce::Justification::centred);
    for (auto* label : { &cpu, &latency, &midi })
    {
        label->setFont (monoFont (12.0f));
        label->setColour (juce::Label::textColourId, Palette::textDim);
    }
    cpu.setJustificationType (juce::Justification::centredRight);

    newButton.onClick = [this] { if (onNew) onNew(); };
    openButton.onClick = [this] { if (onOpen) onOpen(); };
    saveButton.onClick = [this] { if (onSave) onSave(); };
    settingsButton.onClick = [this] { if (onSettings) onSettings(); };
    midiButton.onClick = [this] { if (onMidi) onMidi(); };
    mixerButton.onClick = [this] { if (onMixer) onMixer(); };
    pluginsButton.onClick = [this] { if (onPlugins) onPlugins(); };
    pluginsButton.setTooltip ("Your VST3 / AU effects and instruments: scan, folders, blacklist");

    // the views on screen, any combination: LOOPER (the grid), KEYS (the keyboard and its
    // instrument picker), PEDALBOARD (the live chain). The board mode (what the footswitches
    // do) is separate: Tab, FUNCTION 2 or the board strip's mode badge; a bar marks its view.
    looperView.setTooltip ("Show / hide the Looper: tracks and scenes (F6). The bar under it: the board is in LOOPER mode (Tab switches)");
    keysView.setTooltip ("Show / hide Keys: your MIDI keyboard and the instrument picker (F8)");
    pedalboardView.setTooltip ("Show / hide the Pedalboard: every footswitch as a stompbox on the live track (F7). "
                               "The bar under it: the board is in PEDALBOARD mode (Tab switches)");
    layoutButton.setTooltip ("How the views share the screen: Looper beside Pedalboard / Keys, all side by side, or all stacked (F5 cycles)");
    looperView.setConnectedEdges (juce::Button::ConnectedOnRight);
    keysView.setConnectedEdges (juce::Button::ConnectedOnLeft | juce::Button::ConnectedOnRight);
    pedalboardView.setConnectedEdges (juce::Button::ConnectedOnLeft);
    for (auto* view : { &looperView, &keysView, &pedalboardView })
    {
        view->setClickingTogglesState (false);
        view->setColour (juce::TextButton::buttonOnColourId, Palette::accent.darker (0.35f));
    }
    layoutButton.setComponentID ("compact-control");
    looperView.onClick = [this] { if (onPaneToggle) onPaneToggle (Pane::Looper); };
    keysView.onClick = [this] { if (onPaneToggle) onPaneToggle (Pane::Keys); };
    pedalboardView.onClick = [this] { if (onPaneToggle) onPaneToggle (Pane::Pedalboard); };
    layoutButton.onClick = [this] { if (onLayoutMenu) onLayoutMenu (layoutButton); };

    for (juce::Component* child : std::initializer_list<juce::Component*> {
             &brand, &play, &record, &tempo, &tap, &timeSig, &presets, &metronome, &countIn, &quantize,
             &modeButton, &freeBars, &sceneLoop, &position, &cpu, &latency, &midi, &inputMonitor,
             &inputMonitorLabel, &newButton, &openButton, &saveButton, &settingsButton, &midiButton, &mixerButton, &pluginsButton,
             &looperView, &pedalboardView, &keysView, &layoutButton })
    {
        addAndMakeVisible (child);
        child->setWantsKeyboardFocus (false);
        child->setMouseClickGrabsKeyboardFocus (false);
    }
    refresh (0.0, 0.0f, 0, {}, {}, false, 0.0f);
}

void TransportBar::showPresets()
{
    juce::PopupMenu menu;
    const auto& status = engine.transport();
    for (int i = 0; i < (int) std::size (recordingPresets); ++i)
    {
        const auto& preset = recordingPresets[i];
        const bool selected = status.mode.load() == (int) preset.mode && status.numerator.load() == preset.beats
                           && status.denominator.load() == preset.beatUnit && status.countInBars.load() == preset.countIn
                           && status.quantize.load() == (int) Quantize::Bar;
        menu.addItem (i + 1, preset.name, true, selected);
    }
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (presets),
                        [safe = juce::Component::SafePointer<TransportBar> (this)] (int item)
    {
        if (safe != nullptr && item > 0) safe->applyPreset (item - 1);
    });
}

void TransportBar::applyPreset (int index)
{
    const auto& preset = recordingPresets[index];
    Command command;
    command.type = Command::Type::SetRecordingPreset;
    command.track = (int) preset.mode;
    command.scene = preset.countIn;
    command.i64 = preset.beats;
    command.channels = preset.beatUnit;

    const auto& status = engine.transport();
    const bool regrid = status.numerator.load() != preset.beats || status.denominator.load() != preset.beatUnit
                     || status.mode.load() != (int) preset.mode;
    bool hasClips = false;
    if (regrid)
        for (int t = 0; t < status.numTracks.load() && ! hasClips; ++t)
            for (int s = 0; s < status.numScenes.load() && ! hasClips; ++s)
                hasClips = engine.slotStatus (t, s).getState() != ClipState::Empty;
    if (! hasClips)
    {
        engine.post (command);
        return;
    }

    juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon, "Change the recording grid?",
        "This preset changes how LoopMind lines up future recordings. Existing loop audio keeps its length.",
        "Use Preset", "Cancel", this, juce::ModalCallbackFunction::create (
            [safe = juce::Component::SafePointer<TransportBar> (this), command] (int result)
            {
                if (safe != nullptr && result == 1) safe->engine.post (command);
            }));
}

void TransportBar::post (Command::Type type, int64_t i64, double value)
{
    Command command;
    command.type = type;
    command.i64 = i64;
    command.value = value;
    engine.post (command);
}

void TransportBar::refresh (double cpuUsage, float peakLoad, uint32_t overloads, const juce::String& latencyText, const juce::String& midiText,
                            bool midiOk, float inputPeak)
{
    const auto& ts = engine.transport();
    const auto running = ts.running.load();
    playing = running || ts.stopping.load();
    play.setTitle (playing ? "Stop" : "Play");
    play.setTooltip (playing ? "Stop all (Esc)" : "Play (P)");
    play.setColour (juce::TextButton::buttonColourId, playing ? Palette::playing.darker (0.7f) : Palette::panelLight);
    record.setButtonText (loopCommandLabel (engine, ts.selectedTrack.load(), ts.selectedScene.load()));

    if (const auto mode = engine.fbv().mode(); mode != markedMode)
    {
        markedMode = mode;
        repaint();
    }

    const auto bpm = ts.bpm.load();
    const auto numerator = ts.numerator.load();
    const auto denominator = ts.denominator.load();
    if (! tempo.isMouseButtonDown() && std::abs (tempo.getValue() - bpm) > 0.005)
        tempo.setValue (bpm, juce::dontSendNotification);
    timeSig.setButtonText (juce::String (numerator) + "/" + juce::String (denominator));
    metronome.setButtonText (clickCommandLabel (ts));
    metronome.setToggleState (running && ts.metronomeOn.load(), juce::dontSendNotification);
    if (! inputMonitor.isMouseButtonDown())
        inputMonitor.setValue (engine.getInputMonitorLevel(), juce::dontSendNotification);
    countIn.setSelectedId (ts.countInBars.load() + 1, juce::dontSendNotification);
    quantize.setSelectedId (ts.quantize.load() + 1, juce::dontSendNotification);
    const bool free = ts.mode.load() == (int) LoopMode::Free;
    modeButton.setButtonText (free ? "Free" : "Tempo");
    freeBars.setSelectedId (ts.freeBars.load() + 1, juce::dontSendNotification);
    sceneLoop.setText (sceneLoopText (ts, ts.selectedScene.load(), engine.getSampleRate()), juce::dontSendNotification);
    // Free mode (the default) has no grid to pick: quantize and count-in only apply in Tempo mode
    if (freeBars.isVisible() != free || sceneLoop.isVisible() != free || quantize.isVisible() == free)
    {
        freeBars.setVisible (free);
        sceneLoop.setVisible (free);
        quantize.setVisible (! free);
        countIn.setVisible (! free);
        resized();
    }

    beatCount = juce::jlimit (1, 32, numerator);
    litBeat = -1;
    juce::String counter ("1.1.00");
    const auto sampleRate = engine.getSampleRate();
    if (running && sampleRate > 0.0)
    {
        const TempoGrid grid { sampleRate, bpm, numerator, denominator, ts.origin.load() };
        const auto positionInBeats = (double) (ts.position.load() - grid.origin) / grid.beatLength();
        const auto beat = std::floor (positionInBeats);
        const auto bar = std::floor (beat / beatCount);
        litBeat = (int) (beat - bar * beatCount);
        const auto tick = (int) ((positionInBeats - beat) * 96.0);
        counter = juce::String ((int) bar + 1) + "." + juce::String (litBeat + 1) + "."
                  + juce::String (tick).paddedLeft ('0', 2);
    }
    position.setText (counter, juce::dontSendNotification);
    position.setColour (juce::Label::textColourId, ts.countingIn.load() ? Palette::recording : Palette::text);
    meterLevel = juce::jmax (inputPeak, meterLevel * 0.85f);
    // CPU: the device manager's average, the audio callback's peak load (held, decaying) and a
    // warning while dropouts happen: at a 32-sample buffer one slow callback is an audible crackle.
    loadShown = juce::jmax (peakLoad, loadShown * 0.9f);
    const auto now = juce::Time::getMillisecondCounterHiRes();
    if (overloads < overloadsSeen)
        overloadsSeen = 0;   // the device restarted
    if (overloads > overloadsSeen)
        lastOverloadMs = now;
    overloadsSeen = overloads;
    const bool recentOverload = now - lastOverloadMs < 5000.0;
    juce::String cpuText ("CPU " + juce::String (juce::roundToInt (cpuUsage * 100.0)) + "%  peak "
                          + juce::String (juce::roundToInt (loadShown * 100.0f)) + "%");
    if (recentOverload)
        cpuText = "OVERLOAD  peak " + juce::String (juce::roundToInt (loadShown * 100.0f)) + "%";
    cpu.setText (cpuText, juce::dontSendNotification);
    cpu.setColour (juce::Label::textColourId, recentOverload ? Palette::recording
                                               : loadShown > 0.8f ? juce::Colours::orange : Palette::text);
    cpu.setTooltip ("Audio processing load: average, and the slowest recent callback against its time budget.\n"
                    + juce::String (overloads) + " overloads (dropouts, heard as crackle) since the audio device started."
                    + (overloads > 0 ? "\nRaise the buffer size in Audio Settings, or use fewer amp models / replayed effect chains."
                                     : juce::String()));
    latency.setText (latencyText, juce::dontSendNotification);
    latency.setTooltip (latencyText);
    midi.setText (midiText, juce::dontSendNotification);
    midi.setTooltip (midiText);
    midi.setColour (juce::Label::textColourId, midiOk ? Palette::playing : Palette::textDim);
    repaint();
}

void TransportBar::paint (juce::Graphics& g)
{
    g.fillAll (Palette::panel);
    g.setColour (Palette::line);
    g.drawHorizontalLine (getHeight() - 1, 0.0f, (float) getWidth());

    const auto meter = meterBounds.toFloat();
    const auto db = 20.0f * std::log10 (juce::jmax (1.0e-4f, meterLevel));
    const auto fraction = juce::jlimit (0.0f, 1.0f, 1.0f + db / 60.0f);
    g.fillRoundedRectangle (meter, 2.0f);
    if (fraction > 0.0f)
    {
        g.setColour (db > -1.0f ? Palette::recording : db > -9.0f ? Palette::overdubbing : Palette::playing);
        g.fillRoundedRectangle (meter.withWidth (fraction * meter.getWidth()), 2.0f);
    }
}

void TransportBar::setPanes (const PaneLayout& panes)
{
    shownPanes = panes;
    looperView.setToggleState (panes.isVisible (Pane::Looper), juce::dontSendNotification);
    keysView.setToggleState (panes.isVisible (Pane::Keys), juce::dontSendNotification);
    pedalboardView.setToggleState (panes.isVisible (Pane::Pedalboard), juce::dontSendNotification);
    layoutButton.setEnabled (panes.visibleCount() > 1);
    repaint();
}

void TransportBar::paintOverChildren (juce::Graphics& g)
{
    {
        // the board mode: a bar under the view that matches what the footswitches do now
        const auto& marked = markedMode == BoardMode::Pedalboard ? pedalboardView : looperView;
        const auto bar = marked.getBounds().toFloat().removeFromBottom (3.0f).reduced (10.0f, 0.0f).translated (0.0f, 4.0f);
        g.setColour (markedMode == BoardMode::Pedalboard ? Palette::accent : Palette::playing);
        g.fillRoundedRectangle (bar, 1.5f);
    }

    auto brandBounds = brand.getBounds().toFloat().reduced (10.0f, 0.0f);
    if (mark != nullptr)
        mark->drawWithin (g, brandBounds.removeFromLeft (24.0f).reduced (1.0f),
                          juce::RectanglePlacement::centred, 1.0f);
    g.setColour (Palette::text);
    g.setFont (uiFont (17.0f, true));
    g.drawText ("LoopMind", brandBounds.withTrimmedLeft (5.0f), juce::Justification::centredLeft);

    const auto arrow = presets.getBounds().toFloat().withSizeKeepingCentre (9.0f, 4.5f);
    juce::Path chevron;
    chevron.startNewSubPath (arrow.getX(), arrow.getY());
    chevron.lineTo (arrow.getCentreX(), arrow.getBottom());
    chevron.lineTo (arrow.getRight(), arrow.getY());
    g.strokePath (chevron, juce::PathStrokeType (1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    const auto icon = play.getBounds().toFloat().withSizeKeepingCentre (12.0f, 12.0f);
    if (playing)
        g.fillRoundedRectangle (icon, 2.0f);
    else
    {
        juce::Path triangle;
        triangle.addTriangle (icon.getX() + 1.0f, icon.getY() - 1.0f, icon.getX() + 1.0f, icon.getBottom() + 1.0f,
                              icon.getRight() + 1.0f, icon.getCentreY());
        g.fillPath (triangle);
    }

    const auto step = juce::jmin (9.0f, (float) position.getWidth() / (float) (beatCount + 1));
    const auto x0 = (float) position.getBounds().getCentreX() - (float) (beatCount - 1) * step * 0.5f;
    const auto y = (float) position.getBottom() + 3.0f;
    for (int i = 0; i < beatCount; ++i)
    {
        const auto size = i == litBeat ? 4.0f : juce::jmin (3.0f, step - 0.5f);
        g.setColour (i == litBeat ? Palette::playing : Palette::textQuiet.withAlpha (0.45f));
        g.fillEllipse (x0 + (float) i * step - size * 0.5f, y, size, size);
    }
}

void TransportBar::resized()
{
    auto r = getLocalBounds().reduced (12, 8);
    auto top = r.removeFromTop (44).reduced (0, 3);
    r.removeFromTop (8);
    auto bottom = r.removeFromTop (30);

    // LOOPER | KEYS | PEDALBOARD (+ Layout), prominent at the right of the top row: they keep
    // their room on a narrow window (the controls on the left give way)
    {
        auto views = top.removeFromRight (juce::jlimit (240, 420, top.getWidth() - 980));
        layoutButton.setBounds (views.removeFromRight (juce::jmin (66, views.getWidth() / 6)).reduced (3, 4));
        looperView.setBounds (views.removeFromLeft (views.getWidth() * 30 / 100));
        keysView.setBounds (views.removeFromLeft (views.getWidth() * 30 / 70));
        pedalboardView.setBounds (views);
        top.removeFromRight (8);
    }
    brand.setBounds (top.removeFromLeft (120));
    top.removeFromLeft (8);
    play.setBounds (top.removeFromLeft (38));
    record.setBounds (top.removeFromLeft (108).reduced (2, 0));
    position.setBounds (top.removeFromLeft (99).withTrimmedBottom (9));
    tempo.setBounds (top.removeFromLeft (88).reduced (2, 2));
    tap.setBounds (top.removeFromLeft (55).reduced (1, 0));
    auto meterChoice = top.removeFromLeft (50).reduced (2, 0);
    presets.setBounds (meterChoice.removeFromBottom (14));
    timeSig.setBounds (meterChoice);
    top.removeFromLeft (8);
    modeButton.setBounds (top.removeFromLeft (79).reduced (1, 0));
    top.removeFromLeft (7);
    {
        auto grid = top.removeFromLeft (juce::jmin (219, juce::jmax (0, top.getWidth() - 112)));
        if (sceneLoop.isVisible())
            sceneLoop.setBounds (grid.reduced (4, 0));
        else
        {
            quantize.setBounds (grid.removeFromLeft (109).reduced (2, 0));
            countIn.setBounds (grid.reduced (2, 0));
        }
    }
    metronome.setBounds (top.removeFromLeft (juce::jmin (112, top.getWidth())).reduced (2, 0));

    newButton.setBounds (bottom.removeFromLeft (52).reduced (1, 0));
    openButton.setBounds (bottom.removeFromLeft (56).reduced (1, 0));
    saveButton.setBounds (bottom.removeFromLeft (54).reduced (1, 0));
    bottom.removeFromLeft (6);
    settingsButton.setBounds (bottom.removeFromLeft (113).reduced (1, 0));
    midiButton.setBounds (bottom.removeFromLeft (91).reduced (1, 0));
    mixerButton.setBounds (bottom.removeFromLeft (73).reduced (1, 0));
    pluginsButton.setBounds (bottom.removeFromLeft (80).reduced (1, 0));
    bottom.removeFromLeft (7);
    if (freeBars.isVisible()) freeBars.setBounds (bottom.removeFromLeft (139).reduced (2, 0));
    inputMonitorLabel.setBounds (bottom.removeFromLeft (48));
    auto live = bottom.removeFromLeft (62);
    meterBounds = live.removeFromTop (6).reduced (3, 1);
    inputMonitor.setBounds (live);
    bottom.removeFromLeft (9);
    midi.setBounds (bottom.removeFromLeft (juce::jlimit (92, 150, bottom.getWidth() / 3)));
    cpu.setBounds (bottom.removeFromRight (124));
    latency.setBounds (bottom);
}
} // namespace lm
