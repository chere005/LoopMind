#include "TransportBar.h"
#include "PerformanceLabels.h"
#include "FbvBoard.h"
#include "VolumeSlider.h"
#include "LoopMindAssets.h"

#include <array>
#include <bit>

namespace lm
{
namespace
{
constexpr int cpuWidth = 44, cpuGap = 6;
constexpr int cpuTopMinWidth = 1200;

// Use the same 22 x 16 pane diagram in the menu and the closed picker.
juce::Path layoutDiagram (PanePreset preset)
{
    juce::Path path;
    auto pane = [&path] (float x, float y, float width, float height)
    {
        path.addRoundedRectangle (x, y, width, height, 1.5f);
    };
    switch (preset)
    {
        case PanePreset::Default:
            pane (0, 0, 6, 16);
            pane (8, 0, 6, 16);
            pane (16, 0, 6, 7);
            pane (16, 9, 6, 7);
            break;
        case PanePreset::Perform:
            pane (0, 0, 22, 10);
            pane (0, 12, 22, 4);
            break;
        case PanePreset::Arrange:
            pane (0, 0, 10, 16);
            pane (12, 0, 10, 16);
            break;
        case PanePreset::Studio:
            pane (0, 0, 10, 16);
            pane (12, 0, 10, 7);
            pane (12, 9, 10, 7);
            break;
        case PanePreset::Focus:
            path.setUsingNonZeroWinding (false);
            pane (0, 0, 22, 16);
            pane (2, 2, 18, 12);
            break;
        case PanePreset::Custom:
            pane (0, 0, 8, 9);
            pane (0, 11, 8, 5);
            pane (10, 0, 12, 5);
            pane (10, 7, 12, 9);
            break;
    }
    return path;
}

struct LayoutPickerLook final : LoopMindLookAndFeel
{
    void positionComboBoxText (juce::ComboBox& box, juce::Label& label) override
    {
        LoopMindLookAndFeel::positionComboBoxText (box, label);
        label.setBorderSize ({ 0, 38, 0, 2 });
    }

    void drawComboBox (juce::Graphics& g, int w, int h, bool down, int x, int y, int bw, int bh, juce::ComboBox& box) override
    {
        LoopMindLookAndFeel::drawComboBox (g, w, h, down, x, y, bw, bh, box);
        const int id = box.getSelectedId();
        const auto preset = id > 0 ? (PanePreset) (id - 1) : PanePreset::Custom;
        g.setColour (Palette::playing);
        g.fillPath (layoutDiagram (preset), juce::AffineTransform::translation (10.0f, (float) (h - 16) * 0.5f));
    }

    juce::PopupMenu::Options getOptionsForComboBoxPopupMenu (juce::ComboBox& box, juce::Label& label) override
    {
        // Keep the short list below the picker instead of scrolling the
        // first rows out of sight to line up the active row with the label.
        return LoopMindLookAndFeel::getOptionsForComboBoxPopupMenu (box, label).withItemThatMustBeVisible (0);
    }

    void drawPopupMenuItemWithOptions (juce::Graphics& g, const juce::Rectangle<int>& area, bool highlighted,
                                       const juce::PopupMenu::Item& item, const juce::PopupMenu::Options& options) override
    {
        LoopMindLookAndFeel::drawPopupMenuItemWithOptions (g, area, highlighted, item, options);
        // JUCE uses the normal checkmark slot for the diagram. Keep the check on the right.
        if (item.isTicked)
        {
            const auto tick = getTickShape (1.0f);
            const auto slot = area.toFloat().removeFromRight (32.0f).withSizeKeepingCentre (14.0f, 14.0f);
            g.setColour (highlighted ? Palette::text : Palette::playing);
            g.fillPath (tick, tick.getTransformToScaleToFit (slot, true));
        }
    }
};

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
    mixerButton.setComponentID ("compact-control");
    mixerButton.setTooltip ("Open Mixer (F9 or X)");
    mixerButton.onClick = [this] { if (onMixer) onMixer(); };
    saveButton.setComponentID ("compact-control");
    saveButton.setTooltip ("Save project and all WAVs (Ctrl+S)");
    saveButton.onClick = [this] { if (onSave) onSave(); };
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
    toStart.setComponentID ("transport-return");
    toStart.setTitle ("Stop and go to the beginning");
    toStart.setTooltip ("Stop and go to the beginning (Home): of the selected loop or the loop region, "
                        "then of the song when pressed again");
    toStart.onClick = [this] { if (onSongReturn) onSongReturn(); };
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

    position.setBorderSize ({ 0, 1, 0, 1 });
    timeSig.setComponentID ("compact-control");
    revealTarget.setComponentID ("compact-control");
    position.setJustificationType (juce::Justification::centred);
    cpu.setButtonText ("CPU");
    cpu.setMouseCursor (juce::MouseCursor::PointingHandCursor);
    cpu.onClick = [this] { if (onSettings) onSettings(); };
    for (auto* label : { &latency, &midi })
    {
        label->setFont (monoFont (Type::caption));
        label->setColour (juce::Label::textColourId, Palette::textDim);
        label->setMinimumHorizontalScale (Type::minimumScale);
        label->setBorderSize ({ 0, 2, 0, 2 });
        label->setJustificationType (juce::Justification::centredRight);
        label->setMouseCursor (juce::MouseCursor::PointingHandCursor);
        label->addMouseListener (this, false);
    }

    layoutPickerLook = std::make_unique<LayoutPickerLook>();
    layoutPicker.setLookAndFeel (layoutPickerLook.get());
    layoutPicker.setTitle ("Layout");
    layoutPicker.setTooltip ("Select a layout. In Focus, choose one view to fill the workspace.");
    for (const auto preset : { PanePreset::Default, PanePreset::Perform, PanePreset::Arrange, PanePreset::Studio, PanePreset::Focus })
    {
        auto icon = std::make_unique<juce::DrawablePath>();
        icon->setPath (layoutDiagram (preset));
        icon->setFill (Palette::text);
        layoutPicker.getRootMenu()->addItem ((int) preset + 1, panePresetName (preset), true, false, std::move (icon));
    }
    layoutPicker.setTextWhenNothingSelected (panePresetName (PanePreset::Custom));
    layoutPicker.setColour (juce::ComboBox::outlineColourId, Palette::playing.withAlpha (0.72f));
    layoutPicker.onChange = [this]
    {
        if (const auto id = layoutPicker.getSelectedId(); id > 0 && onPreset)
            onPreset ((PanePreset) (id - 1));
    };
    resetSplit.onClick = [this]
    {
        const auto& action = shownPanes.focused == Pane::Count ? onResetSplit : onRestore;
        if (action) action();
    };
    revealTarget.onClick = [this] { if (onRevealTarget) onRevealTarget(); };
    revealTarget.setTooltip ("Show the pane that Play and Record currently control");
    boardMode.onClick = [this] { if (onBoardMode) onBoardMode(); };
    layoutButton.setTitle ("Pane arrangement");
    layoutButton.setTooltip ("Arrange panes in columns, side by side or stacked (F5)");
    for (auto* button : paneButtons)
    {
        button->onClick = [this, button] { if (onPaneToggle) onPaneToggle (button->pane); };
        addAndMakeVisible (button);
        button->setWantsKeyboardFocus (false);
        button->setMouseClickGrabsKeyboardFocus (false);
    }
    layoutButton.onClick = [this] { if (onLayoutMenu) onLayoutMenu (layoutButton); };

    for (juce::Component* child : std::initializer_list<juce::Component*> {
             &brand, &saveButton, &mixerButton, &toStart, &play, &record, &tempo, &timeSig, &metronome, &modeButton, &sceneLoop, &position,
             &cpu, &latency, &midi, &inputMonitor, &inputMonitorLabel, &masterVolume, &masterVolumeLabel,
             &layoutPicker, &resetSplit, &boardMode, &revealTarget, &layoutButton })
    {
        addAndMakeVisible (child);
        child->setWantsKeyboardFocus (false);
        child->setMouseClickGrabsKeyboardFocus (false);
    }
    toStart.setVisible (false);   // Multitrack only (refresh shows it)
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
    menu.addItem (11, "Default project folder...");
    menu.addItem (menuItem (12, "Undo project edit", "Ctrl+Z"));
    menu.addItem (menuItem (13, "Redo project edit", "Ctrl+Y"));
    const auto source = engine.appMode() == AppMode::Song ? juce::String ("Multitrack") : "Scene " + juce::String (engine.transport().selectedScene.load() + 1);
    menu.addSectionHeader ("Export " + source);
    menu.addItem (14, "Mixdown to stereo WAV...");
    menu.addItem (15, "Export track stems...");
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
                                                 &safe->onAbout, &safe->onProjectDirectory, &safe->onUndo, &safe->onRedo,
                                                 &safe->onMixdown, &safe->onStems };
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
        else if (e.eventComponent == &latency && onSettings)
            onSettings();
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

void TransportBar::refreshSongRecordText()
{
    const auto status = engine.songRecordStatus();
    const auto count = std::popcount (engine.songArmMask());
    const auto text = status.active || status.requested ? juce::String ("Stop Recording")
                    : count > 1 ? "Record " + juce::String (count) + " tracks" : juce::String ("Record Multitrack");
    record.setTitle (text);
    record.setButtonText (recordNarrow && text == "Record Multitrack" ? juce::String ("Record") : text);
}

void TransportBar::refresh (double cpuUsage, float peakLoad, uint32_t overloads, const juce::String& latencyText, const juce::String& midiText,
                            bool midiOk, float inputPeak)
{
    const auto& ts = engine.transport();
    const bool songMode = engine.appMode() == AppMode::Song;
    const auto running = songMode ? engine.song().isPlaying() : ts.running.load();
    playing = songMode ? running : running || ts.stopping.load();
    play.setTitle (playing ? "Stop" : "Play");
    play.setTooltip (songMode ? (playing ? "Stop Multitrack (Space, Esc)" : "Play Multitrack (Space, P)")
                              : (playing ? "Stop all (Esc)" : "Play (P)"));
    play.setColour (juce::TextButton::buttonColourId, playing ? Palette::playing.darker (0.7f) : Palette::panelLight);
    if (songMode)
    {
        const auto status = engine.songRecordStatus();
        const bool recording = status.active || status.requested;
        refreshSongRecordText();
        record.setColour (juce::TextButton::buttonColourId, recording ? Palette::recording.darker (0.2f) : Palette::recording.darker (0.73f));
        record.setTooltip ("Record all armed tracks together, or the selected track if none are armed. Press R again to stop recording.");
    }
    else
    {
        record.setTitle ({});
        record.setButtonText (loopCommandLabel (engine, ts.selectedTrack.load(), ts.selectedScene.load()));
        record.setColour (juce::TextButton::buttonColourId, Palette::recording.darker (0.73f));
        record.setTooltip (juce::String::fromUTF8 ("Record, close, then mute / unmute the loop in the selected cell (Space or A–D on the FBV). "
                                                   "Press mode OVERDUB: overdub instead of mute; the clip's right-click menu always overdubs"));
    }
    if (songMode != songShown)
    {
        songShown = songMode;
        modeButton.setVisible (! songMode);
        toStart.setVisible (songMode);
        sceneLoop.setVisible (false);   // resized shows it again in Loop mode when there is room
        resized();
    }

    const auto pedals = engine.fbv().mode() == BoardMode::Pedalboard;
    boardMode.setButtonText (pedals ? "FBV Pedals" : "FBV Looper");
    boardMode.setTooltip (boardModeText (engine) + ". Click or press Tab to switch board mode.");

    const auto bpm = ts.bpm.load();
    const auto numerator = ts.numerator.load();
    const auto denominator = ts.denominator.load();
    if (! tempo.isMouseButtonDown() && std::abs (tempo.getValue() - bpm) > 0.005)
        tempo.setValue (bpm, juce::dontSendNotification);
    timeSig.setButtonText (juce::String (numerator) + "/" + juce::String (denominator));
    metronome.setButtonText (clickCommandLabel (engine));
    metronome.setToggleState ((songMode || running) && engine.clickOnForTarget(), juce::dontSendNotification);
    if (! inputMonitor.isMouseButtonDown())
        inputMonitor.setValue (engine.getInputMonitorLevel(), juce::dontSendNotification);
    if (const auto outPosition = VolumeLaw::gainToFader (engine.getMasterVolume());
        ! masterVolume.isMouseButtonDown() && std::abs (masterVolume.getValue() - outPosition) > 1.0e-4)
        masterVolume.setValue (outPosition, juce::dontSendNotification);
    const bool free = ts.mode.load() == (int) LoopMode::Free;
    modeButton.setButtonText (free ? "Free" : "Tempo");
    // what the recording menu has set: Free mode, the scene's loop; Tempo mode, quantize and count-in
    const auto dot = juce::String::fromUTF8 (" \xc2\xb7 ");
    sceneLoop.setText (free ? sceneLoopText (ts, ts.selectedScene.load(), engine.clipRate())
                            : "Quantize " + juce::String (quantizeNames[juce::jlimit (0, 3, ts.quantize.load())]).toLowerCase()
                                  + dot + countInText (ts.countInBars.load()),
                       juce::dontSendNotification);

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
    cpu.refresh (cpuUsage, peakLoad, overloads);
    if (latency.getText() != latencyText || midi.getText() != midiText)
    {
        latency.setText (latencyText, juce::dontSendNotification);
        latency.setTooltip (latencyText);
        midi.setText (midiText, juce::dontSendNotification);
        midi.setTooltip (midiText);
        layoutStatus();
    }
    midi.setColour (juce::Label::textColourId, midiOk ? Palette::playing : Palette::textDim);
    repaint();
}

void TransportBar::CpuButton::refresh (double average, float peak, uint32_t overloads)
{
    const auto now = juce::Time::getMillisecondCounterHiRes();
    const auto current = load.update (average, peak, overloads, now);
    recentPeak = juce::jmax (recentPeak, peak);
    if (current == level && now < nextTooltipMs)
        return;

    level = current;
    const auto state = level == CpuLoad::Level::Overload ? "Recent CPU overload"
                     : level == CpuLoad::Level::High ? "High CPU load" : "Normal CPU load";
    setTitle (juce::String (state) + ". Open Audio Settings");
    setTooltip (juce::String (state) + "\nAverage " + juce::String (juce::roundToInt (average * 100.0))
                + "%    Recent peak " + juce::String (juce::roundToInt (recentPeak * 100.0f)) + "%\n"
                + juce::String (overloads) + (overloads == 1 ? " overload" : " overloads") + " since the audio device started.\n"
                + (overloads > 0 ? "Click to increase the buffer size in Audio Settings." : "Click to open Audio Settings."));
    recentPeak = 0.0f;
    nextTooltipMs = now + 1500.0;
    repaint();
}

void TransportBar::CpuButton::paintButton (juce::Graphics& g, bool over, bool down)
{
    // The outline stays neutral. Only the letters change colour.
    const auto chip = getLocalBounds().withSizeKeepingCentre (34, 22).toFloat().reduced (0.5f);
    g.setColour (down ? Palette::line : Palette::panelLight);
    g.fillRoundedRectangle (chip, 4.0f);
    g.setColour (Palette::textQuiet.withAlpha (over ? 0.85f : 0.48f));
    g.drawRoundedRectangle (chip, 4.0f, 1.0f);
    for (float offset : { -5.0f, 0.0f, 5.0f })
    {
        const float y = chip.getCentreY() + offset;
        g.drawLine (chip.getX() - 3.0f, y, chip.getX(), y, 1.5f);
        g.drawLine (chip.getRight(), y, chip.getRight() + 3.0f, y, 1.5f);
    }
    g.setColour (level == CpuLoad::Level::Overload ? juce::Colour (0xffe38c8c)
                 : level == CpuLoad::Level::High ? juce::Colour (0xffd9bf77) : Palette::textDim);
    g.setFont (uiFont (Type::small, true));
    g.drawText (getButtonText(), getLocalBounds(), juce::Justification::centred);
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

void TransportBar::PaneButton::paintButton (juce::Graphics& g, bool over, bool down)
{
    const auto shown = getToggleState();
    const auto r = getLocalBounds().toFloat().reduced (0.5f);
    const auto fill = shown ? Palette::panel.interpolatedWith (Palette::accent, 0.24f) : Palette::panelLight;
    g.setColour (down ? fill.brighter (0.22f) : over ? fill.brighter (0.1f) : fill);
    g.fillRoundedRectangle (r, 5.0f);
    g.setColour (shown ? Palette::accent.withAlpha (0.7f) : Palette::line);
    g.drawRoundedRectangle (r, 5.0f, 1.0f);
    const auto font = uiFont (Type::body, true);
    const auto width = juce::GlyphArrangement::getStringWidthInt (font, getButtonText());
    if (exclusive && ! shown)
    {
        g.setColour (over ? Palette::text : Palette::textDim);
        g.setFont (font);
        g.drawText (getButtonText(), getLocalBounds(), juce::Justification::centred);
        return;
    }
    auto text = getLocalBounds().withSizeKeepingCentre (width + 19, getHeight());
    const auto centre = text.removeFromLeft (12).toFloat().getCentre();
    const auto x = centre.x, y = centre.y;
    g.setColour (shown ? Palette::accent.brighter (0.6f) : Palette::textQuiet);
    if (shown)
    {
        juce::Path tick;
        tick.startNewSubPath (x - 5.0f, y);
        tick.lineTo (x - 1.5f, y + 3.5f);
        tick.lineTo (x + 5.0f, y - 4.0f);
        g.strokePath (tick, juce::PathStrokeType (2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
    else
    {
        g.fillRoundedRectangle (x - 5.0f, y - 0.8f, 10.0f, 1.6f, 0.8f);
        g.fillRoundedRectangle (x - 0.8f, y - 5.0f, 1.6f, 10.0f, 0.8f);
    }
    g.setColour (shown || over ? Palette::text : Palette::textDim);
    g.setFont (font);
    g.drawText (getButtonText(), text, juce::Justification::centredRight);
}

void TransportBar::setPanes (const PaneLayout& panes)
{
    shownPanes = panes;
    const auto preset = panes.preset();
    const bool focus = preset == PanePreset::Focus;
    layoutPicker.setSelectedId (preset == PanePreset::Custom ? 0 : (int) preset + 1, juce::dontSendNotification);
    for (auto* button : paneButtons)
    {
        button->exclusive = focus;
        const bool visible = panes.isShown (button->pane);
        const bool only = ! focus && visible && panes.visibleCount() == 1;
        button->setToggleState (visible, juce::dontSendNotification);
        button->setEnabled (! only);
        const auto hint = (focus ? "Focus on " : visible ? "Hide " : "Show ") + button->getButtonText();
        button->setTooltip (only ? "At least one pane stays open" : hint + " (" + button->shortcut + ")");
        button->setTitle (only ? button->getButtonText() : hint);
        button->repaint();
    }
    resetSplit.setButtonText (focus ? "Restore layout" : "Reset split");
    resetSplit.setTooltip (focus ? "Leave Focus and restore your previous panes and dividers"
                                : "Restore the default divider positions for this layout");
    resetSplit.setEnabled (focus || panes.visibleCount() > 1);
    layoutButton.setVisible (! focus);
    layoutWorkspaceBar();
    repaint();
}

void TransportBar::setTargetName (const juce::String& name)
{
    if (name != targetName)
    {
        targetName = name;
        repaint (targetBounds);
    }
}

void TransportBar::layoutWorkspaceBar()
{
    auto row = getLocalBounds().removeFromBottom (48).reduced (12, 5);
    const bool focus = shownPanes.focused != Pane::Count;
    const bool wide = getWidth() >= 1140;
    layoutLabel = row.removeFromLeft (60);
    layoutPicker.setBounds (row.removeFromLeft (wide ? 180 : 142).reduced (0, 1));
    row.removeFromLeft (wide ? 28 : 16);
    row = row.reduced (0, 2);
    panesLabel = row.removeFromLeft (54);
    if (! focus)
    {
        layoutButton.setBounds (row.removeFromRight (40));
        row.removeFromRight (6);
    }
    resetSplit.setBounds (row.removeFromRight (focus ? 146 : 100));
    if (getWidth() < 1140)
    {
        row.removeFromRight (6);
        mixerButton.setBounds (row.removeFromRight (60));
    }
    // Keep the CPU indicator available on a compact window.
    if (getWidth() < cpuTopMinWidth)
        cpu.setBounds (row.removeFromRight (cpuWidth + 2 * cpuGap).reduced (cpuGap, 0));
    row.removeFromRight (wide ? 28 : 12);
    const auto font = uiFont (Type::body, true);
    int spare = row.getWidth();
    for (auto* button : paneButtons)
        spare -= juce::GlyphArrangement::getStringWidthInt (font, button->getButtonText()) + 4;
    const auto padding = juce::jmin (110, spare / (int) paneButtons.size());
    for (auto* button : paneButtons)
    {
        const auto w = juce::GlyphArrangement::getStringWidthInt (font, button->getButtonText()) + padding;
        button->setBounds (row.removeFromLeft (w));
        row.removeFromLeft (4);
    }
    const auto target = songShown ? Pane::Song : Pane::Looper;
    revealTarget.setVisible (! shownPanes.isShown (target));
    revealTarget.setButtonText ("Show " + juce::String (paneName (target)));
    revealTarget.setBounds (targetBounds);
}

void TransportBar::paintOverChildren (juce::Graphics& g)
{
    g.setFont (uiFont (Type::caption, true));
    g.setColour (Palette::textQuiet);
    g.drawText ("LAYOUT", layoutLabel, juce::Justification::centredLeft);
    g.drawText (shownPanes.focused == Pane::Count ? "PANES" : "VIEW", panesLabel, juce::Justification::centredLeft);
    if (! revealTarget.isVisible())
    {
        auto target = targetBounds;
        auto line = target.removeFromTop (target.getHeight() / 2);
        g.setColour (songShown ? Palette::recording : Palette::playing);
        const auto name = juce::String (paneName (songShown ? Pane::Song : Pane::Looper)).toUpperCase();
        const auto caption = name + " TARGET";
        g.drawText (juce::GlyphArrangement::getStringWidthInt (g.getCurrentFont(), caption) <= line.getWidth() ? caption : name,
                    line, juce::Justification::centredLeft);
        g.setColour (Palette::text);
        g.setFont (uiFont (Type::small, true));
        g.drawText (targetName, target, juce::Justification::centredLeft);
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

    if (toStart.isVisible())
    {
        // Play's height and centre: a bar, and a triangle that points at it
        const auto r = toStart.getBounds().toFloat().withSizeKeepingCentre (13.0f, 14.0f);
        g.fillRoundedRectangle (r.withWidth (2.5f), 1.0f);
        juce::Path back;
        back.addTriangle (r.getRight(), r.getY(), r.getRight(), r.getBottom(), r.getX() + 2.5f, r.getCentreY());
        g.fillPath (back);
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
    auto row = getLocalBounds().removeFromTop (56).reduced (12, 7);
    // Keep the compact brand and transport until a full MIDI summary fits beside CPU.
    const bool small = getWidth() < 1120, tight = getWidth() < 1580;
    const int gap = small ? 6 : 12;
    const int brandW = small ? 54 : tight ? 60 : 148;
    const int freeW = small ? 68 : tight ? 74 : 80, clickW = small ? 70 : tight ? 88 : 98;
    const int playW = 40, returnW = songShown ? playW + 2 : 0;
    // Keep room for both BPM step buttons and the whole signature.
    const int positionW = tight ? 78 : 98, tempoW = 124, meterW = 52;
    position.setFont (monoFont (tight ? Type::label : Type::displayClock));
    modeButton.setComponentID (small ? "compact-control" : "");
    const int liveW = small ? 66 : tight ? 80 : 92, outW = small ? 72 : tight ? 84 : 98, ioW = liveW + 4 + outW;
    const int boardW = small ? 82 : tight ? 90 : 108;
    const int leftW = brandW + (getWidth() >= 1140 ? 70 : 0) + 66 + (songShown ? 0 : freeW + 4) + clickW;

    const int left = row.getX(), right = row.getRight();
    const int cpuSpace = getWidth() >= cpuTopMinWidth ? cpuWidth + cpuGap : 0;
    const int leftLimit = left + leftW + gap + cpuSpace;
    const int boardX = right - ioW - gap - boardW;
    const int fixedW = returnW + playW + 2 + positionW + tempoW + meterW;
    // The Multitrack's Record gives up the return button's width when the target name needs it.
    recordNarrow = songShown && leftLimit + fixedW + 160 + 112 + 2 * gap > boardX;
    const int recordW = recordNarrow ? 160 - returnW : songShown ? 160 : tight ? 100 : 106;
    const int centreW = fixedW + recordW;
    if (songShown)
        refreshSongRecordText();
    const int x = juce::jlimit (leftLimit, juce::jmax (leftLimit, boardX - 112 - 2 * gap - centreW),
                                (getWidth() - centreW) / 2);
    const int centreEnd = x + centreW;
    auto io = row.withLeft (right - ioW);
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
    boardMode.setBounds (boardX, row.getY() + 3, boardW, row.getHeight() - 6);
    const int targetX = centreEnd + gap;
    targetBounds = row.withX (targetX).withWidth (juce::jmin (195, boardX - gap - targetX));
    layoutWorkspaceBar();

    // left group
    {
        auto l = row.withWidth (leftW);
        brand.setBounds (l.removeFromLeft (brandW));
        l.removeFromLeft (4);
        saveButton.setBounds (l.removeFromLeft (56).reduced (0, 3));
        if (getWidth() >= 1140)
        {
            l.removeFromLeft (4);
            mixerButton.setBounds (l.removeFromLeft (66).reduced (0, 3));
        }
        l.removeFromLeft (6);
        if (! songShown)
        {
            modeButton.setBounds (l.removeFromLeft (freeW).reduced (1, 0));
            l.removeFromLeft (4);
        }
        metronome.setBounds (l.removeFromLeft (clickW).reduced (2, 0));
    }

    // centre group
    {
        auto c = row.withX (x).withWidth (centreW);
        if (songShown)
        {
            toStart.setBounds (c.removeFromLeft (playW));
            c.removeFromLeft (2);
        }
        play.setBounds (c.removeFromLeft (playW));
        c.removeFromLeft (2);
        record.setBounds (c.removeFromLeft (recordW).reduced (2, 0));
        position.setBounds (c.removeFromLeft (positionW).withTrimmedBottom (9));
        tempo.setBounds (c.removeFromLeft (tempoW).reduced (3, 4));
        timeSig.setBounds (c.removeFromLeft (meterW).reduced (2, 0));
    }

    if (cpuSpace > 0)
        cpu.setBounds (x - cpuSpace, row.getY() + 4, cpuWidth, 34);

    // Anchor the input status to the CPU indicator, with a fallback on the far right.
    constexpr int statusMin = 80, statusMax = 340, sceneMin = 160, sceneMax = 300;
    auto leftRoom = row.withX (left + leftW).withRight (x - gap - cpuSpace);
    auto rightRoom = row.withX (targetBounds.getRight() + gap).withRight (boardX - gap);
    leftRoom.setWidth (juce::jmax (0, leftRoom.getWidth()));
    rightRoom.setWidth (juce::jmax (0, rightRoom.getWidth()));
    if (leftRoom.getWidth() >= statusMin)
        statusArea = leftRoom.removeFromRight (juce::jmin (statusMax, leftRoom.getWidth())).withTrimmedLeft (6);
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
    const auto fits = [this] (const juce::Label& label)
    {
        return label.getText().isNotEmpty()
            && juce::GlyphArrangement::getStringWidthInt (label.getFont(), label.getText()) + 4 <= statusArea.getWidth();
    };
    midi.setVisible (fits (midi));
    latency.setVisible (fits (latency));
    auto area = statusArea;
    if (midi.isVisible())
        midi.setBounds (area.removeFromTop (latency.isVisible() ? area.getHeight() / 2 : area.getHeight()));
    if (latency.isVisible())
        latency.setBounds (area);
}
} // namespace lm
