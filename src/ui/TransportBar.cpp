#include "TransportBar.h"
#include "PerformanceLabels.h"
#include "VolumeSlider.h"
#include "LoopMindAssets.h"

#include <array>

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

// the recording menu's item ids
enum : int
{
    kFreeItem = 1, kTempoItem = 2,
    kFreeBarsBase = 10,    // + 0 (auto), 1, 2, 4, 8
    kQuantizeBase = 30,    // + Quantize
    kCountInBase = 40,     // + bars 0..4
    kPresetBase = 50       // + preset index
};

constexpr const char* quantizeNames[] { "Off", "Beat", "Bar", "Loop" };

juce::PopupMenu::Item menuItem (int id, const juce::String& text, const juce::String& keys = {}, bool ticked = false)
{
    juce::PopupMenu::Item item (text);
    item.itemID = id;
    item.shortcutKeyDescription = keys;
    item.isTicked = ticked;
    return item;
}

juce::String countInText (int bars)
{
    return bars <= 0 ? juce::String ("No count-in") : "Count-in " + juce::String (bars) + (bars == 1 ? " bar" : " bars");
}
}

TransportBar::TransportBar (Engine& e) : engine (e)
{
    mark = juce::Drawable::createFromImageData (LoopMindAssets::logo_svg, LoopMindAssets::logo_svgSize);
    brand.setTitle ("LoopMind menu");
    brand.setTooltip ("Projects (New, Open, Save), Mixer, Audio settings, MIDI / FBV, Plugins, Metronome, About");
    brand.onClick = [this] { showAppMenu(); };

    play.setComponentID ("transport-play");
    play.onClick = [this]
    {
        if (engine.appMode() == AppMode::Song)
        {
            if (onSongPlay) onSongPlay();
            return;
        }
        post (engine.transport().running.load() ? Command::Type::StopAll : Command::Type::TransportPlay);
    };
    record.onClick = [this]
    {
        if (engine.appMode() == AppMode::Song)
        {
            if (onSongRecord) onSongRecord();
            return;
        }
        engine.postAction (Action::Cycle);
    };

    record.setColour (juce::TextButton::buttonColourId, Palette::recording.darker (0.73f));
    record.setTooltip (juce::String::fromUTF8 ("Record, close, then mute / unmute the loop in the selected cell (Space or A–D on the FBV). "
                                               "Press mode OVERDUB: overdub instead of mute; the clip's right-click menu always overdubs"));

    tempo.setRange (20.0, 400.0, 0.01);
    tempo.setMouseDragSensitivity (400);
    tempo.setNumDecimalPlacesToDisplay (1);
    tempo.setTextBoxStyle (juce::Slider::TextBoxLeft, false, 58, 30);
    tempo.setIncDecButtonsMode (juce::Slider::incDecButtonsDraggable_Vertical);
    tempo.setTooltip ("Tempo in BPM: click - / + for 1 BPM, drag them up or down, scroll, or double-click the number to type it");
    countIn.setTooltip ("Count-in before recording a loop (Tempo mode): click to turn it on or off, right-click for 1-4 bars");
    countIn.setClickingTogglesState (false);
    countIn.setColour (juce::TextButton::buttonOnColourId, Palette::accent);
    countIn.onClick = [this]
    {
        if (juce::ModifierKeys::currentModifiers.isPopupMenu())
            return;
        const auto bars = engine.transport().countInBars.load();
        if (bars > 0)
            lastCountIn = bars;
        post (Command::Type::SetCountIn, bars > 0 ? 0 : std::max (1, lastCountIn));
    };
    countIn.addMouseListener (this, false);
    tempo.onValueChange = [this] { post (Command::Type::SetTempo, 0, tempo.getValue()); };

    timeSig.setTooltip ("Metronome settings, accents and routing");
    timeSig.onClick = [this] { if (onMetronome) onMetronome(); };
    metronome.setTooltip ("Start or mute the click (C)");
    metronome.setColour (juce::TextButton::buttonOnColourId, Palette::playing.darker (0.75f));
    metronome.onClick = [this] { engine.postAction (Action::ToggleMetronome); };

    inputMonitor.setRange (0.0, 1.0);
    inputMonitor.setTooltip ("Live input: its level meter, and how loud you hear it (monitoring volume)");
    inputMonitor.onValueChange = [this]
    {
        engine.setInputMonitorLevel ((float) inputMonitor.getValue());
        if (onInputMonitorLevelChanged) onInputMonitorLevelChanged ((float) inputMonitor.getValue());
    };
    inputMonitorLabel.setFont (uiFont (Type::caption, true));
    inputMonitorLabel.setColour (juce::Label::textColourId, Palette::textDim);
    inputMonitorLabel.setTooltip (inputMonitor.getTooltip());

    // OUT: the master level, the track fader's law (0 dB in the middle, up to +12 dB, double-click for 0 dB)
    configureTrackVolumeSlider (masterVolume);
    masterVolume.setPopupDisplayEnabled (true, false, nullptr);
    masterVolume.setTooltip ("Master output level: 0 dB in the middle, up to +12 dB (double-click for 0 dB). "
                             "The same level as the mixer's Master strip and fader 9");
    masterVolume.onValueChange = [this]
    {
        engine.setMasterVolume (VolumeLaw::faderToGain (masterVolume.getValue()));
        if (onMasterVolumeChanged) onMasterVolumeChanged();
    };
    masterVolumeLabel.setFont (uiFont (Type::caption, true));
    masterVolumeLabel.setColour (juce::Label::textColourId, Palette::textDim);
    masterVolumeLabel.setTooltip (masterVolume.getTooltip());

    // Free / Tempo, with the first loop length (Free), quantize and count-in (Tempo) and the
    // recording presets in its menu; the line beside it says what is set
    modeButton.setTooltip ("Free: the first loop sets the tempo. Tempo: whole bars at the set tempo. "
                           "The menu: first loop length, quantize, count-in, recording presets");
    modeButton.onClick = [this] { showRecordingMenu (modeButton); };

    sceneLoop.setFont (uiFont (Type::small, false));
    sceneLoop.setColour (juce::Label::textColourId, Palette::textDim);
    sceneLoop.setMouseCursor (juce::MouseCursor::PointingHandCursor);
    sceneLoop.setJustificationType (juce::Justification::centredLeft);
    sceneLoop.setTooltip ("Each scene has its own loop: its first recording sets the length and tempo; "
                          "later recordings start on the press and close on a loop boundary. Click: the recording menu");
    sceneLoop.addMouseListener (this, false);

    position.setFont (monoFont (Type::displayClock));
    position.setJustificationType (juce::Justification::centred);
    for (auto* label : { &cpu, &latency, &midi })
    {
        label->setFont (monoFont (Type::caption));
        label->setColour (juce::Label::textColourId, Palette::textDim);
        label->setMinimumHorizontalScale (Type::minimumScale);
        label->setBorderSize ({ 0, 2, 0, 2 });
    }
    // CPU over MIDI and the device, on one left edge; MIDI opens the MIDI settings, the rest the audio settings
    for (auto* label : { &cpu, &latency, &midi })
    {
        label->setJustificationType (juce::Justification::centredLeft);
        label->setMouseCursor (juce::MouseCursor::PointingHandCursor);
        label->addMouseListener (this, false);
    }

    // the views on screen, any combination: LOOPER (the grid), KEYS (the keyboard and its
    // instrument picker), PEDALBOARD (the live chain). The board mode (what the footswitches
    // do) is separate: Tab, FUNCTION 2 or the board strip's mode badge; a bar marks its view.
    looperView.setTooltip ("Show / hide the Looper: tracks and scenes (F6). The bar under it: the board is in LOOPER mode (Tab switches)");
    keysView.setTooltip ("Show / hide Keys: your MIDI keyboard and the instrument picker (F8)");
    songView.setTooltip ("Show / hide the Song: the multitrack timeline; drag loops from the Looper into it (F10)");
    editView.setTooltip ("Show / hide Edit: one song item at full size (F11)");
    pedalboardView.setTooltip ("Show / hide the Pedalboard: every footswitch as a stompbox on the live track (F7). "
                               "The bar under it: the board is in PEDALBOARD mode (Tab switches)");
    layoutButton.setTitle ("Layout");
    layoutButton.setTooltip ("Layout: how the views share the screen: Looper beside Pedalboard / Keys, all side by side, "
                             "all stacked, or one view (F5 cycles)");
    // main group (LOOPER SONG) then the tools (KEYS PEDALBOARD EDIT), one joined strip
    looperView.setConnectedEdges (juce::Button::ConnectedOnRight);
    for (auto* view : { &songView, &keysView, &pedalboardView, &editView })
        view->setConnectedEdges (juce::Button::ConnectedOnLeft | juce::Button::ConnectedOnRight);
    layoutButton.setConnectedEdges (juce::Button::ConnectedOnLeft);
    for (auto* view : { &looperView, &songView, &keysView, &pedalboardView, &editView })
    {
        view->setClickingTogglesState (false);
        view->setColour (juce::TextButton::buttonOnColourId, Palette::accent.darker (0.35f));
    }
    looperView.onClick = [this] { if (onPaneToggle) onPaneToggle (Pane::Looper); };
    keysView.onClick = [this] { if (onPaneToggle) onPaneToggle (Pane::Keys); };
    pedalboardView.onClick = [this] { if (onPaneToggle) onPaneToggle (Pane::Pedalboard); };
    songView.onClick = [this] { if (onPaneToggle) onPaneToggle (Pane::Song); };
    editView.onClick = [this] { if (onPaneToggle) onPaneToggle (Pane::Edit); };
    layoutButton.onClick = [this] { if (onLayoutMenu) onLayoutMenu (layoutButton); };

    for (juce::Component* child : std::initializer_list<juce::Component*> {
             &brand, &play, &record, &tempo, &timeSig, &countIn, &metronome, &modeButton, &sceneLoop, &position,
             &cpu, &latency, &midi, &inputMonitor, &inputMonitorLabel, &masterVolume, &masterVolumeLabel,
             &looperView, &songView, &keysView, &pedalboardView, &editView, &layoutButton })
    {
        addAndMakeVisible (child);
        child->setWantsKeyboardFocus (false);
        child->setMouseClickGrabsKeyboardFocus (false);
    }
    countIn.setVisible (false);   // Tempo mode only (refresh shows it)
    refresh (0.0, 0.0f, 0, {}, {}, false, 0.0f);
}

juce::PopupMenu TransportBar::appMenu() const
{
    juce::PopupMenu menu;
    menu.addSectionHeader ("Project");
    menu.addItem (menuItem (1, "New project", "Ctrl+N"));
    menu.addItem (menuItem (2, juce::String::fromUTF8 ("Open\xe2\x80\xa6"), "Ctrl+O"));
    menu.addItem (menuItem (3, "Save", "Ctrl+S"));
    menu.addItem (menuItem (4, juce::String::fromUTF8 ("Save as\xe2\x80\xa6"), "Ctrl+Shift+S"));
    menu.addSectionHeader ("Setup");
    menu.addItem (menuItem (5, "Mixer", "F9 / X"));
    menu.addItem (menuItem (6, juce::String::fromUTF8 ("Audio settings\xe2\x80\xa6"), "Ctrl+,"));
    menu.addItem (menuItem (7, juce::String::fromUTF8 ("MIDI / FBV Shortboard\xe2\x80\xa6")));
    menu.addItem (menuItem (8, juce::String::fromUTF8 ("Plugins\xe2\x80\xa6")));
    menu.addItem (menuItem (9, juce::String::fromUTF8 ("Metronome\xe2\x80\xa6")));
    if (boardMenu)
        menu.addSubMenu ("Board", boardMenu());
    menu.addSeparator();
    menu.addItem (menuItem (10, juce::String::fromUTF8 ("About LoopMind, updates\xe2\x80\xa6")));
    return menu;
}

void TransportBar::showAppMenu()
{
    appMenu().showMenuAsync (juce::PopupMenu::Options().withTargetComponent (brand),
                             [safe = juce::Component::SafePointer<TransportBar> (this)] (int item)
    {
        if (safe == nullptr)
            return;
        const std::function<void()>* actions[] { &safe->onNew, &safe->onOpen, &safe->onSave, &safe->onSaveAs, &safe->onMixer,
                                                 &safe->onSettings, &safe->onMidi, &safe->onPlugins, &safe->onMetronome,
                                                 &safe->onAbout };
        if (item >= 1 && item <= (int) std::size (actions) && *actions[item - 1])
            (*actions[item - 1])();
        else if (item >= 100 && safe->onBoardMenu)
            safe->onBoardMenu (item);
    });
}

juce::PopupMenu TransportBar::recordingMenu() const
{
    const auto& status = engine.transport();
    const bool free = status.mode.load() == (int) LoopMode::Free;
    juce::PopupMenu menu;
    menu.addSectionHeader ("Recording");
    menu.addItem (kFreeItem, "Free: the first loop sets the tempo", true, free);
    menu.addItem (kTempoItem, "Tempo: whole bars at the set tempo", true, ! free);
    if (free)
    {
        menu.addSectionHeader ("First loop");
        const auto bars = status.freeBars.load();
        menu.addItem (kFreeBarsBase, "Auto bars", true, bars == 0);
        for (int b : { 1, 2, 4, 8 })
            menu.addItem (kFreeBarsBase + b, juce::String (b) + (b == 1 ? " bar" : " bars"), true, bars == b);
    }
    else
    {
        juce::PopupMenu quantize, countIn;
        for (int q = 0; q < (int) std::size (quantizeNames); ++q)
            quantize.addItem (kQuantizeBase + q, quantizeNames[q], true, status.quantize.load() == q);
        for (int bars = 0; bars <= 4; ++bars)
            countIn.addItem (kCountInBase + bars, countInText (bars), true, status.countInBars.load() == bars);
        menu.addSubMenu ("Quantize: " + juce::String (quantizeNames[juce::jlimit (0, 3, status.quantize.load())]), quantize);
        menu.addSubMenu (countInText (status.countInBars.load()), countIn);
    }
    juce::PopupMenu presets;
    for (int i = 0; i < (int) std::size (recordingPresets); ++i)
    {
        const auto& preset = recordingPresets[i];
        const bool selected = status.mode.load() == (int) preset.mode && status.numerator.load() == preset.beats
                           && status.denominator.load() == preset.beatUnit && status.countInBars.load() == preset.countIn
                           && status.quantize.load() == (int) Quantize::Bar;
        presets.addItem (kPresetBase + i, preset.name, true, selected);
    }
    menu.addSeparator();
    menu.addSubMenu ("Recording presets", presets);
    return menu;
}

void TransportBar::showRecordingMenu (juce::Component& target)
{
    recordingMenu().showMenuAsync (juce::PopupMenu::Options().withTargetComponent (target),
                                   [safe = juce::Component::SafePointer<TransportBar> (this)] (int item)
    {
        if (safe != nullptr && item > 0) safe->recordingChosen (item);
    });
}

void TransportBar::recordingChosen (int item)
{
    if (item == kFreeItem || item == kTempoItem)
        post (Command::Type::SetMode, (int) (item == kFreeItem ? LoopMode::Free : LoopMode::Tempo));
    else if (item >= kFreeBarsBase && item <= kFreeBarsBase + 8)
        post (Command::Type::SetFreeBars, item - kFreeBarsBase);
    else if (item >= kQuantizeBase && item < kQuantizeBase + (int) std::size (quantizeNames))
        post (Command::Type::SetQuantize, item - kQuantizeBase);
    else if (item >= kCountInBase && item <= kCountInBase + 4)
        post (Command::Type::SetCountIn, item - kCountInBase);
    else if (item >= kPresetBase && item < kPresetBase + (int) std::size (recordingPresets))
        applyPreset (item - kPresetBase);
}

void TransportBar::mouseUp (const juce::MouseEvent& e)
{
    if (e.eventComponent == &sceneLoop && e.mouseWasClicked())
        showRecordingMenu (sceneLoop);
    if (e.mouseWasClicked() && ! e.mods.isPopupMenu())
    {
        if (e.eventComponent == &midi && onMidi)
            onMidi();
        else if ((e.eventComponent == &cpu || e.eventComponent == &latency) && onSettings)
            onSettings();
    }
    if (e.eventComponent == &countIn && e.mods.isPopupMenu())
    {
        juce::PopupMenu menu;
        for (int bars = 0; bars <= 4; ++bars)
            menu.addItem (kCountInBase + bars, countInText (bars), true, engine.transport().countInBars.load() == bars);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (countIn),
                            [safe = juce::Component::SafePointer<TransportBar> (this)] (int item)
        {
            if (safe != nullptr && item > 0) safe->recordingChosen (item);
        });
    }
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
    const bool songMode = engine.appMode() == AppMode::Song;
    const auto running = songMode ? engine.song().isPlaying() : ts.running.load();
    playing = songMode ? running : running || ts.stopping.load();
    play.setTitle (playing ? "Stop" : "Play");
    play.setTooltip (songMode ? (playing ? "Stop the song (Space, Esc)" : "Play the song (Space, P)")
                              : (playing ? "Stop all (Esc)" : "Play (P)"));
    play.setColour (juce::TextButton::buttonColourId, playing ? Palette::playing.darker (0.7f) : Palette::panelLight);
    if (songMode)
    {
        const auto status = engine.songRecordStatus();
        const bool recording = status.active || status.requested;
        record.setButtonText (recording ? "Stop Recording" : "Record Song");
        record.setColour (juce::TextButton::buttonColourId, recording ? Palette::recording.darker (0.2f) : Palette::recording.darker (0.73f));
        record.setTooltip ("Punch in on the selected SONG track at the playhead (the song starts if stopped), press again to punch out (R). The mode follows where you work; F12 toggles Loop / Song");
    }
    else
    {
        record.setButtonText (loopCommandLabel (engine, ts.selectedTrack.load(), ts.selectedScene.load()));
        record.setColour (juce::TextButton::buttonColourId, Palette::recording.darker (0.73f));
        record.setTooltip (juce::String::fromUTF8 ("Record, close, then mute / unmute the loop in the selected cell (Space or A–D on the FBV). "
                                                   "Press mode OVERDUB: overdub instead of mute; the clip's right-click menu always overdubs"));
    }
    if (songMode != songShown)
    {
        songShown = songMode;
        modeButton.setVisible (! songMode);
        sceneLoop.setVisible (false);   // resized shows it again in Loop mode when there is room
        countIn.setVisible (! songMode && ts.mode.load() != (int) LoopMode::Free);
        resized();
    }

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
    if (const auto outPosition = VolumeLaw::gainToFader (engine.getMasterVolume());
        ! masterVolume.isMouseButtonDown() && std::abs (masterVolume.getValue() - outPosition) > 1.0e-4)
        masterVolume.setValue (outPosition, juce::dontSendNotification);
    const bool free = ts.mode.load() == (int) LoopMode::Free;
    modeButton.setButtonText (free ? "Free" : "Tempo");
    // what the recording menu has set: Free mode, the scene's loop; Tempo mode, quantize and count-in
    const auto dot = juce::String::fromUTF8 (" \xc2\xb7 ");
    sceneLoop.setText (free ? sceneLoopText (ts, ts.selectedScene.load(), engine.getSampleRate())
                            : "Quantize " + juce::String (quantizeNames[juce::jlimit (0, 3, ts.quantize.load())]).toLowerCase()
                                  + dot + countInText (ts.countInBars.load()),
                       juce::dontSendNotification);
    const auto bars = ts.countInBars.load();
    countIn.setButtonText (bars <= 0 ? juce::String ("No count") : "Count " + juce::String (bars));
    countIn.setToggleState (bars > 0, juce::dontSendNotification);
    if (free != freeShown)
    {
        freeShown = free;
        modeButton.repaint();
        countIn.setVisible (! free && ! songShown);
        resized();
    }

    beatCount = juce::jlimit (1, 32, numerator);
    litBeat = -1;
    juce::String counter ("1.1.00");
    const auto sampleRate = engine.getSampleRate();
    if (songMode && sampleRate > 0.0 && bpm > 1.0)
    {
        // the song's own position, in bars from the start of the song
        const TempoGrid grid { sampleRate, bpm, numerator, denominator, 0 };
        const auto positionInBeats = (double) engine.song().position() / grid.beatLength();
        const auto beat = std::floor (positionInBeats);
        const auto bar = std::floor (beat / beatCount);
        litBeat = running ? (int) (beat - bar * beatCount) : -1;
        const auto tick = (int) ((positionInBeats - beat) * 96.0);
        counter = juce::String ((int) bar + 1) + "." + juce::String ((int) (beat - bar * beatCount) + 1) + "."
                  + juce::String (tick).paddedLeft ('0', 2);
    }
    else if (running && sampleRate > 0.0)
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
    position.setColour (juce::Label::textColourId, ! songMode && ts.countingIn.load() ? Palette::recording : Palette::text);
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
    cpuShort = "CPU " + juce::String (juce::roundToInt (cpuUsage * 100.0)) + "%";
    if (recentOverload)
    {
        cpuText = "OVERLOAD  peak " + juce::String (juce::roundToInt (loadShown * 100.0f)) + "%";
        cpuShort = "OVERLOAD";
    }
    cpuFull = cpuText;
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
    layoutStatus();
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
    g.setColour (Palette::panelLight);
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
    songView.setToggleState (panes.isVisible (Pane::Song), juce::dontSendNotification);
    editView.setToggleState (panes.isVisible (Pane::Edit), juce::dontSendNotification);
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

    // the LoopMind menu: the mark, the name and a chevron
    auto brandBounds = brand.getBounds().toFloat().reduced (10.0f, 0.0f);
    if (mark != nullptr)
        mark->drawWithin (g, brandBounds.removeFromLeft (24.0f).reduced (1.0f),
                          juce::RectanglePlacement::centred, 1.0f);
    g.setColour (Palette::text);
    drawChevron (g, brandBounds.removeFromRight (10.0f));
    g.setFont (uiFont (Type::label, true));
    if (brandBounds.getWidth() > 80.0f)   // a narrow bar: the mark and the chevron
        g.drawText ("LoopMind", brandBounds.withTrimmedLeft (5.0f), juce::Justification::centredLeft);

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
    // three groups in one row. Left: the menu, Free / count-in (Loop mode) and the click. Centre,
    // on the bar's own middle: Play, Record, the position, the tempo and the meter. Right: IN / OUT
    // and the views. The status lines (CPU, the scene's loop) take the room between the groups.
    // A narrow window shifts the centre group off-centre, then drops IN / OUT, never overlaps.
    auto row = getLocalBounds().reduced (12, 9);
    const bool tight = getWidth() < 1200;
    const int gap = 12, viewsMin = 310;

    const int brandW = tight ? 60 : 84, freeW = tight ? 74 : 80, countW = tight ? 68 : 86, clickW = tight ? 88 : 98;
    const int playW = 40, recordW = tight ? 100 : 106, positionW = tight ? 66 : 82, tempoW = tight ? 112 : 124, meterW = tight ? 50 : 46;
    const int centreW = playW + 2 + recordW + positionW + tempoW + meterW;
    const int liveW = tight ? 94 : 88, outW = tight ? 100 : 94, ioW = liveW + 4 + outW;
    // the left group is measured as in Loop mode, so the centre does not move when the mode does
    const bool tempoMode = engine.transport().mode.load() != (int) LoopMode::Free;
    const int leftW = brandW + 8 + freeW + 4 + (tempoMode ? countW : 0) + clickW;

    const int left = row.getX(), right = row.getRight();
    const int leftLimit = left + leftW + gap;
    const auto largestX = [&] (bool io) { return right - gap - (viewsMin + 10 + (io ? ioW + 8 : 0)) - centreW; };
    const bool showIo = largestX (true) >= leftLimit;
    const int x = juce::jmax (leftLimit, juce::jmin ((getWidth() - centreW) / 2, largestX (showIo)));

    // right: IN / OUT, then LOOPER | SONG | KEYS | PEDALBOARD | EDIT (+ the Layout chevron); the
    // full labels shorten when they do not fit (the tooltips keep the full names)
    const int centreEnd = x + centreW;
    const int viewsW = juce::jlimit (viewsMin, juce::jmax (viewsMin, juce::jmin (540, row.getWidth() - 966)),
                                     right - (centreEnd + gap) - (showIo ? ioW + 8 : 0) - 10);
    auto views = row.withLeft (right - viewsW);
    {
        layoutButton.setBounds (views.removeFromRight (34));
        const std::array<juce::TextButton*, 5> buttons { &looperView, &songView, &keysView, &pedalboardView, &editView };
        const char* full[] { "LOOPER", "SONG", "KEYS", "PEDALBOARD", "EDIT" };
        const char* shortened[] { "LOOPER", "SONG", "KEYS", "PEDAL", "EDIT" };
        const auto font = getLookAndFeel().getTextButtonFont (looperView, views.getHeight());
        const auto textWidth = [&font] (const char* const* labels, int i) { return juce::GlyphArrangement::getStringWidthInt (font, labels[i]) + 26; };
        int fullTotal = 0;
        for (int i = 0; i < 5; ++i)
            fullTotal += textWidth (full, i);
        const auto* labels = fullTotal <= views.getWidth() ? full : shortened;
        int total = 0;
        for (int i = 0; i < 5; ++i)
            total += textWidth (labels, i);
        const auto width = views.getWidth();
        int given = 0, used = 0;
        for (int i = 0; i < 5; ++i)
        {
            buttons[(size_t) i]->setButtonText (labels[i]);
            used += textWidth (labels, i);
            const auto edge = i == 4 ? width : width * used / total;   // spare room shared in proportion
            buttons[(size_t) i]->setBounds (views.removeFromLeft (edge - given));
            given = edge;
        }
    }
    const int viewsLeft = right - viewsW;

    // IN: the live input, its meter over its monitoring level; OUT: the master level
    for (juce::Component* c : std::initializer_list<juce::Component*> { &inputMonitor, &inputMonitorLabel, &masterVolume, &masterVolumeLabel })
        c->setVisible (showIo);
    if (showIo)
    {
        auto io = row.withX (viewsLeft - 10 - ioW).withWidth (ioW);
        auto live = io.removeFromLeft (liveW);
        inputMonitorLabel.setBounds (live.removeFromLeft (24));
        auto meter = live.withSizeKeepingCentre (live.getWidth(), 30);
        meterBounds = meter.removeFromTop (6).reduced (3, 1);
        inputMonitor.setBounds (meter);
        io.removeFromLeft (4);
        masterVolumeLabel.setBounds (io.removeFromLeft (30));
        auto slider = io.withSizeKeepingCentre (io.getWidth(), 30);
        slider.removeFromTop (6);
        masterVolume.setBounds (slider);
    }
    else
    {
        meterBounds = {};
        for (juce::Component* c : std::initializer_list<juce::Component*> { &inputMonitor, &inputMonitorLabel, &masterVolume, &masterVolumeLabel })
            c->setBounds ({});
    }
    const int rightEdge = (showIo ? viewsLeft - 10 - ioW : viewsLeft) - gap;

    // left group
    {
        auto l = row.withWidth (leftW);
        brand.setBounds (l.removeFromLeft (brandW));
        l.removeFromLeft (8);
        if (! songShown)
        {
            modeButton.setBounds (l.removeFromLeft (freeW).reduced (1, 0));
            l.removeFromLeft (4);
            if (countIn.isVisible())
                countIn.setBounds (l.removeFromLeft (countW).reduced (1, 0));
        }
        metronome.setBounds (l.removeFromLeft (clickW).reduced (2, 0));
    }

    // centre group
    {
        auto c = row.withX (x).withWidth (centreW);
        play.setBounds (c.removeFromLeft (playW));
        c.removeFromLeft (2);
        record.setBounds (c.removeFromLeft (recordW).reduced (2, 0));
        position.setBounds (c.removeFromLeft (positionW).withTrimmedBottom (9));
        tempo.setBounds (c.removeFromLeft (tempoW).reduced (3, 4));
        timeSig.setBounds (c.removeFromLeft (meterW).reduced (2, 0));
    }

    // the status lines in the room between the groups: CPU over MIDI and the device (messages pop
    // up under the bar: MainComponent), preferably beside the menu; the scene's loop right of the centre
    constexpr int statusMin = 140, statusMax = 340, sceneMin = 160, sceneMax = 300;
    auto leftRoom = row.withX (left + leftW).withRight (x - gap);
    auto rightRoom = row.withX (centreEnd + gap + 8).withRight (rightEdge);
    leftRoom.setWidth (juce::jmax (0, leftRoom.getWidth()));
    rightRoom.setWidth (juce::jmax (0, rightRoom.getWidth()));
    const bool statusLeft = leftRoom.getWidth() >= statusMin;
    if (statusLeft)
        statusArea = leftRoom.removeFromLeft (juce::jmin (statusMax, leftRoom.getWidth())).withTrimmedLeft (6);
    else if (rightRoom.getWidth() >= statusMin)
    {
        statusArea = rightRoom.removeFromRight (juce::jmin (statusMax, rightRoom.getWidth()));
        rightRoom.removeFromRight (8);
    }
    else
        statusArea = {};
    statusArea = statusArea.withSizeKeepingCentre (statusArea.getWidth(), juce::jmin (statusArea.getHeight(), 34));
    sceneLoop.setVisible (! songShown && rightRoom.getWidth() >= sceneMin);
    if (sceneLoop.isVisible())
        sceneLoop.setBounds (rightRoom.removeFromLeft (juce::jmin (sceneMax, rightRoom.getWidth())));
    layoutStatus();
}

void TransportBar::layoutStatus()
{
    // never a truncated fragment: a text that does not fit is hidden (CPU and the device matter
    // more than the MIDI line)
    const auto widthOf = [] (const juce::Label& l, const juce::String& t) { return juce::GlyphArrangement::getStringWidthInt (l.getFont(), t) + 14; };
    const auto need = [&widthOf] (const juce::Label& l) { return widthOf (l, l.getText()); };
    auto status = statusArea;
    const auto top = status.removeFromTop (status.getHeight() / 2);
    cpu.setText (widthOf (cpu, cpuFull) <= top.getWidth() ? cpuFull : cpuShort, juce::dontSendNotification);
    cpu.setVisible (cpu.getText().isNotEmpty() && need (cpu) <= top.getWidth());
    cpu.setBounds (top);
    const auto width = status.getWidth();
    const auto latencyNeed = need (latency), midiNeed = need (midi);
    const bool showLatency = latency.getText().isNotEmpty() && latencyNeed <= width;
    const bool showMidi = midi.getText().isNotEmpty() && midiNeed + (showLatency ? latencyNeed : 0) <= width;
    latency.setVisible (showLatency);
    midi.setVisible (showMidi);
    if (showMidi)
        midi.setBounds (status.removeFromLeft (midiNeed));
    if (showLatency)
        latency.setBounds (status.removeFromLeft (latencyNeed));
}
} // namespace lm