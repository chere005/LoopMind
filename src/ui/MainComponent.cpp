#include "MainComponent.h"
#include "../model/VocalStyles.h"
#include "../model/ProjectExport.h"
#include "../model/PedalboardLayout.h"
#include "../model/LoopStack.h"
#include "../model/MidiTakes.h"
#include "../model/ProjectMigration.h"
#include "../midi/BoardKeys.h"
#include "../midi/MidiDuplicateFilter.h"
#include "MidiLearnPanel.h"
#include "MetronomePanel.h"
#include "MixerPanel.h"
#include "InputSelector.h"
#include "LoopMindAssets.h"
#include "SettingsPanel.h"
#include "InstrumentPanel.h"
#include "MidiEditor.h"
#include "../audio/AudioSetup.h"
#include "../stems/StemModelFile.h"
#include "../stems/StemSplitter.h"

#include <bit>
#include <mutex>

namespace lm
{
namespace
{
class AboutPanel : public juce::Component
{
public:
    explicit AboutPanel (bool autoCheck = true, std::function<void()> checkNow = {},
                         std::function<void (bool)> setAutoCheck = {})
    {
        mark = juce::Drawable::createFromImageData (LoopMindAssets::logo_svg, LoopMindAssets::logo_svgSize);
        licenses.setMultiLine (true);
        licenses.setReadOnly (true);
        licenses.setFont (uiFont (Type::body));
        licenses.setText (juce::String::fromUTF8 (LoopMindAssets::ThirdPartyNotices_txt,
                                                 LoopMindAssets::ThirdPartyNotices_txtSize), false);
        addAndMakeVisible (licenses);

        checkButton.onClick = [checkNow = std::move (checkNow)] { if (checkNow) checkNow(); };
        addAndMakeVisible (checkButton);
        autoToggle.setToggleState (autoCheck, juce::dontSendNotification);
        autoToggle.onClick = [this, setAutoCheck = std::move (setAutoCheck)]
        {
            if (setAutoCheck) setAutoCheck (autoToggle.getToggleState());
        };
        addAndMakeVisible (autoToggle);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (Palette::background);
        auto heading = getLocalBounds().reduced (20, 12).removeFromTop (60);
        if (mark != nullptr)
            mark->drawWithin (g, heading.removeFromLeft (72).reduced (4).toFloat(), juce::RectanglePlacement::centred, 1.0f);
        heading.removeFromLeft (7);
        g.setColour (Palette::text);
        g.setFont (uiFont (Type::title, true));
        g.drawText ("LoopMind", heading.removeFromTop (33), juce::Justification::centredLeft);
        g.setColour (Palette::textDim);
        g.setFont (monoFont (Type::small));
        g.drawText (JUCE_APPLICATION_VERSION_STRING, heading, juce::Justification::centredLeft);
        g.setFont (uiFont (Type::small));
        g.drawText ("Cabinet IRs: AK-SPKRS by Adventure Kid (adventurekid.se), CC BY 4.0",
                    20, 76, getWidth() - 40, 20, juce::Justification::centredLeft);
        g.drawText ("Salamander Grand Piano v3 by Alexander Holm, CC BY 3.0",
                    20, 96, getWidth() - 40, 20, juce::Justification::centredLeft);
        g.setColour (Palette::text);
        g.setFont (uiFont (Type::body, true));
        g.drawText ("Software licenses", 20, 119, getWidth() - 40, 24, juce::Justification::centredLeft);
    }

    void resized() override
    {
        licenses.setBounds (getLocalBounds().reduced (20).withTrimmedTop (126));
        checkButton.setBounds (getWidth() - 200, 14, 180, 26);
        autoToggle.setBounds (getWidth() - 200, 44, 190, 22);
    }

private:
    std::unique_ptr<juce::Drawable> mark;
    juce::TextEditor licenses;
    juce::TextButton checkButton { "Check for updates..." };
    juce::ToggleButton autoToggle { "Check automatically" };
};
} // namespace

MainComponent::MainComponent (bool snapshot) : snapshotMode (snapshot)
{
    juce::LookAndFeel::setDefaultLookAndFeel (&lookAndFeel);
    setWantsKeyboardFocus (true);

    if (! snapshotMode)
        hadSettings = settings.load();
    engine.setMaxClipSeconds (settings.maxClipSeconds);
    engine.setInputMonitorLevel ((float) settings.inputMonitorLevel);
    engine.mapping().fromVar (settings.midiMappings);
    engine.setBoardSwitches ({ settings.boardSwitchScenes, settings.boardTrackPage, settings.boardScenePage });
    engine.setFcbPages ({ settings.fcbTrackPage, settings.fcbScenePage });
    engine.setBoardMode (settings.boardMode);
    engine.setPressMode (settings.pressMode);
    engine.setMuteTiming (settings.muteTiming);
    engine.setRecordHoldSeconds (settings.recordHoldSeconds);
    engine.setSceneSwitch (settings.sceneSwitch);
    grid.refreshSceneSwitch();
    engine.setStompAssignments (settings.boardStomps);
    {
        Command c;
        c.type = Command::Type::SetCalibration;
        c.value = settings.calibrationMs;
        engine.post (c);
        c.type = Command::Type::SetFeedback;
        c.value = settings.feedback;
        engine.post (c);
        // looper first: the first loop of each scene sets that scene's length and tempo
        // (Tempo-mode recording presets stay in the transport's preset menu)
        c.type = Command::Type::SetMode;
        c.i64 = (int) LoopMode::Free;
        engine.post (c);
    }

    transportBar.onProjectDirectory = [this] { chooseProjectsRoot(); };
    transportBar.onNew = [this] { newProject(); };
    transportBar.onOpen = [this] { openProject(); };
    transportBar.onUndo = [this] { undoProject (false); };
    transportBar.onRedo = [this] { undoProject (true); };
    transportBar.onMixdown = [this] { startExport (false); };
    transportBar.onStems = [this] { startExport (true); };
    transportBar.onSave = [this] { saveProject (false); };
    transportBar.onSaveAs = [this] { saveProject (true); };
    transportBar.onSettings = [this] { showSettings(); };
    transportBar.onMidi = [this] { showMidiPanel(); };
    transportBar.onMixer = [this] { showMixer(); };
    transportBar.onMetronome = [this] { showMetronome(); };
    transportBar.onAbout = [this] { showAbout(); };
    transportBar.onInputMonitorLevelChanged = [this] (float v) { settings.inputMonitorLevel = v; };
    transportBar.onMasterVolumeChanged = [this] { edited(); };
    transportBar.onPaneToggle = [this] (Pane p) { togglePane (p); };
    transportBar.onPreset = [this] (PanePreset p) { selectLayout (p); };
    transportBar.onResetSplit = [this] { selectLayout (panes.getLayout().preset(), true); };
    transportBar.onRestore = [this] { focusPane (Pane::Count); };
    transportBar.onBoardMode = [this] { setBoardMode (otherBoardMode (engine.fbv().mode())); };
    transportBar.onRevealTarget = [this] { revealTarget(); };
    panes.onFocus = [this] (Pane pane) { focusPane (pane); };
    transportBar.onLayoutMenu = [this] (juce::Component& target) { showLayoutMenu (target); };
    addAndMakeVisible (transportBar);

    grid.onError = [this] (const juce::String& m) { showError (m); };
    grid.onEditTrackFx = [this] (int track) { openMixer (MixerStripKind::Track, track, true); };
    grid.onEditTrackVocals = [this] (int track)
    {
        openMixer (MixerStripKind::Track, track, false);
        selectMixerTrack (track);   // (a mixer that was open keeps its own selection)
    };
    songView.onSongTrackVocalsChanged = [this]
    {
        if (mixerWindow != nullptr)
            static_cast<MixerPanel*> (mixerWindow->getContentComponent())->refreshFromProject();
    };
    grid.onTrackVocalsChanged = [this] (int) { songView.onSongTrackVocalsChanged(); };
    grid.onDuplicateTrack = [this] (int track) { duplicateTrack (track); };
    grid.onDeleteTrack = [this] (int track) { deleteLoopTrack (track); };
    grid.onSceneSwitchChanged = [this] (SceneSwitch value) { settings.sceneSwitch = value; saveSettings(); };
    grid.onTrackInputChosen = [this] (int channel, bool stereo) { trackInputChosen (channel, stereo); };
    grid.onProjectEdited = [this] { edited(); };
    grid.onRemoveTrack = [this] (int track) { boardController.removeTrack (track); edited(); };
    grid.onMoveTrack = [this] (int from, int to) { moveLoopTrack (from, to); };
    grid.onLayoutChanged = [this]
    {
        if (panes.getLayout().preset() == PanePreset::Perform)
            resized();   // give a tall stack room before the grid scrolls it into view
        layoutGrid();
    };
    songView.onEditSongTrackFx = [this] (int track) { openMixer (MixerStripKind::SongTrack, track, true); };
    songView.onProjectEdited = [this] { edited(); };
    // (the project's undo keeps no state while anything records: an edit of a finished loop waits for one)
    grid.onKeepLoop = [this] (int t, int s) { return history.holdsLoop (engine, t, s) || checkpoint (false); };
    songView.onKeepItem = [this] (int id)
    {
        const auto* item = song.find (id);
        return item == nullptr || history.holdsTake (*item) || checkpoint (false);
    };
    song.onMessage = [this] (const juce::String& m) { showError (m); };
    panes.onPaneMouseDown = [this] (Pane pane)
    {
        if (pane == Pane::Looper) followWork (WorkFocus::LooperPane);
        else if (pane == Pane::Song) followWork (WorkFocus::SongPane);
    };
    songView.onWorking = [this] (WorkFocus focus) { followWork (focus); };
    transportBar.onSongPlay = [this] { songView.togglePlay(); };
    transportBar.onSongReturn = [this] { songView.stopAndReturn(); };
    transportBar.onSongRecord = [this] { songRecordToggle(); };
    grid.onLoopDragBegin = [this] (const juce::Image& i) { loopDragBegin (i); };
    grid.onLoopDragMove = [this] (const juce::var& w, juce::Point<int> p) { return loopDragMove (w, p); };
    grid.onLoopDragEnd = [this] (const juce::var& w, juce::Point<int> p, bool d) { loopDragEnd (w, p, d); };
    addChildComponent (dragGhost);
    gridViewport.setViewedComponent (&grid, false);
    gridViewport.setScrollBarsShown (true, true);
    looperPane.addAndMakeVisible (gridViewport);
    looperPane.onResized = [this] { layoutLooperPane(); };
    pedalboard.onAssignmentsChanged = [this]
    {
        settings.boardStomps = engine.stompAssignments();
        saveSettings();
    };
    pedalboard.onToggleBoardMode = [this] { setBoardMode (otherBoardMode (engine.fbv().mode())); };
    pedalboard.onBoardSlot = [this] (BoardSlot slot, bool down) { sendBoardSwitch (slot, down); };
    boardController.onBoardChanged = [this]
    {
        settings.boardStomps = engine.stompAssignments();
        saveSettings();
    };
    pedalboard.onEditInputFx = [this] { showInputFx(); };

    boardStrip.onBoard = [this] { toggleBoard(); };
    boardStrip.onTuner = [this]
    {
        if (deviceManager.getCurrentAudioDevice() != nullptr)
            postAction (Action::ShowTuner);
        else
            showError ("Choose an audio input in Audio Settings to use the tuner");
    };
    boardStrip.setFooterChoice (settings.footerBoard);
    boardStrip.onFooterChoice = [this] (FooterBoard choice)
    {
        settings.footerBoard = choice;
        boardStrip.setFooterChoice (choice);
        saveSettings();
        resized();
        if (onMinimumSizeChanged) onMinimumSizeChanged();
    };
    addAndMakeVisible (boardStrip);
    performPedals.onAssignmentsChanged = pedalboard.onAssignmentsChanged;
    performPedals.onToggleBoardMode = pedalboard.onToggleBoardMode;
    performPedals.onBoardSlot = pedalboard.onBoardSlot;
    boardStrip.onBoardSlot = pedalboard.onBoardSlot;
    performPedals.onEditInputFx = pedalboard.onEditInputFx;
    performPedals.onTuner = boardStrip.onTuner;
    addChildComponent (performPedals);
    addChildComponent (performRack);
    transportBar.boardMenu = [this] { return boardStrip.boardMenu(); };
    transportBar.onBoardMenu = [this] (int item) { boardStrip.boardMenuChosen (item); };
    boardController.onStatus = [this] (const juce::String& m) { showError (m); };
    boardController.onFxChanged = [this]
    {
        edited();
        if (mixerWindow != nullptr)
            if (auto* panel = static_cast<MixerPanel*> (mixerWindow->getContentComponent()); ! panel->isStackOnly())
                panel->refreshFromProject();
    };
    board.onClose = [this] { board.setVisible (false); };
    tuner.onClose = [this] { postAction (Action::DismissTuner); };
    boardStrip.onToggleBoardMode = [this] { setBoardMode (otherBoardMode (engine.fbv().mode())); };
    keys.onClose = [this]
    {
        if (panes.getLayout().focused == Pane::Keys)
            focusPane (Pane::Count);
        else
            togglePane (Pane::Keys);
    };
    keys.onEdited = [this] { edited(); saveSettings(); };
    keys.onEditVocals = [this] (int track) { grid.onEditTrackVocals (track); };
    keys.preferredKeyboard = [this] { return settings.lastKeyboard; };
    keys.onKeyboardPlayed = [this] (const juce::String& name)
    {
        if (name != settings.lastKeyboard)
        {
            settings.lastKeyboard = name;
            saveSettings();
        }
    };
    keys.keyboards = [this]
    {
        std::vector<std::pair<uint32_t, juce::String>> list;
        for (const auto& k : midiRouter.getKeyboards())
            if (k.connected())
                list.emplace_back (midiDeviceId (k.key), k.name);
        return list;
    };
    installInstrumentHooks();
    // the main area: any combination of the Looper, Keys and Pedalboard (saved last time).
    // Each has a usable minimum size: a pane given less scrolls.
    panes.setContent (Pane::Looper, looperPane, {}, { 420, 240 });
    panes.setContent (Pane::Pedalboard, pedalboard, { 480, 220 }, { 480, 220 });
    panes.setContent (Pane::Keys, keys, {}, { KeysOverlay::kMinimumWidth, KeysOverlay::kMinimumHeight });
    panes.setContent (Pane::Song, songView, {}, { 480, 175 });
    panes.setContent (Pane::Edit, stemEditor, { 480, 190 }, { 480, 190 });
    // Loops with all its scenes (its viewport has 9 px each side), and Multitrack in the default proportion
    const auto roomy = GridComponent::minimumContentSize (1, kDefaultSceneCount).x + 18;
    panes.setRoomyWidth (Pane::Looper, roomy);
    panes.setRoomyWidth (Pane::Song, (int) std::ceil (roomy * (1.0 - PaneLayout::kDefaultLoops) / PaneLayout::kDefaultLoops));
    panes.setRoomyWidth (Pane::Edit, roomy);
    panes.setTitleRowToolbar (Pane::Song, 860, [this] (int left, int right) { songView.setTitleRow (left, right); });
    song.onChanged = [this]
    {
        edited();
        songView.songChanged();
        stemEditor.repaint();
    };
    songView.onMessage = [this] (const juce::String& message) { showError (message); };
    songView.onEditItem = [this] (int id)
    {
        if (! panes.isPaneShown (Pane::Edit))
            togglePane (Pane::Edit);
        stemEditor.showItem (id);
    };
    stemEditor.snapMode = [this] { return songView.snapSetting(); };
    stemEditor.stopAtEndWanted = [this] { return songView.stopsAtEnd(); };
    stemEditor.onClose = [this]
    {
        if (panes.getLayout().focused == Pane::Edit)
            focusPane (Pane::Count);
        else if (panes.isPaneShown (Pane::Edit))
            togglePane (Pane::Edit);
    };
    panes.setAction (Pane::Looper, "Add to Multitrack", "Copy the loop to the selected Multitrack lane at the playhead, using Snap", [this]
    {
        const auto& ts = engine.transport();
        songView.addLoopAtPlayhead (ts.selectedTrack.load(), ts.selectedScene.load());
    });
    panes.setAction (Pane::Song, "Edit clip", "Open the selected Multitrack clip in the Track pane", [this]
    {
        if (songView.selection().size() == 1)
            songView.onEditItem (songView.selection().front());
    });
    panes.onLayoutChanged = [this]
    {
        settings.panes = panes.getLayout();
        saveSettings();
    };
    addAndMakeVisible (panes);
    addChildComponent (board);
    addChildComponent (tuner);
    // status messages pop up under the top bar for a few seconds (never a dialog)
    toast.setFont (uiFont (Type::label, true));
    toast.setJustificationType (juce::Justification::centred);
    toast.setColour (juce::Label::backgroundColourId, Palette::panelLight);
    toast.setColour (juce::Label::outlineColourId, Palette::overdubbing.withAlpha (0.7f));
    toast.setColour (juce::Label::textColourId, Palette::text);
    toast.setMinimumHorizontalScale (Type::minimumScale);
    toast.setInterceptsMouseClicks (false, false);
    addChildComponent (toast);
    shownMode = engine.fbv().mode();   // the board mode saved last time; the panes as saved
    setPanes (settings.panes);
    panes.setActiveEdge (Pane::Looper, Palette::playing);
    if (settings.songMode)
        setAppMode (true, false);

    if (snapshotMode)
        prepareSnapshotDemo();
    else
    {
        initialiseAudio();
        midiRouter.onWantedChanged = [this] { saveSettings(); };
        midiRouter.start (settings.wantedMidiInputs, ! hadSettings, settings.knownMidiInputs);
        attachKeyboards();
        keyboardConfigSeen = engine.keyboardHub().getConfigVersion();
        // app open: the input chain plays the default sound (else the factory "Clean") on the
        // input last chosen in a track's selector; track 1 monitors and records it
        ProjectIO::setNewTrackInput (engine, 0, newTrackInput());
        ProjectIO::installTrackChains (engine, project);   // every track: the whole chain, all off
        ProjectIO::installDefaultTracks (engine, project);   // track 1 audio, track 5 instrument
        boardController.loadStartupSound (false, 0);
        markSessionSaved();

        update::AppUpdates::Hooks hooks;
        hooks.session = [this] { return updateSession(); };
        hooks.saveProject = [this] (std::function<void (bool)> done)
        {
            saveProject (false, [this, done] (bool saved)
            {
                if (saved && exporter)   // the restart waits for the stems this save started
                    afterStems = [this, done] (bool written) { done (written && ! updateSession().unsaved); };
                else
                    done (saved && ! stemsRefused);
            });
        };
        hooks.skippedVersion = [this] { return settings.updateSkippedVersion; };
        hooks.setSkippedVersion = [this] (const juce::String& v) { settings.updateSkippedVersion = v; saveSettings(); };
        hooks.automaticChecks = [this] { return settings.updateAutoCheck; };
        updates = std::make_unique<update::AppUpdates> (*this, std::move (hooks));
        updates->onBadgeChanged = [this] { resized(); };
        addChildComponent (updates->badge());
        updates->start();

        // user plugins: the rack, the mixer's plugin section, and a background scan of new
        // or changed plugins (never blocking: each one is checked in a child process)
        pluginLibrary = std::make_unique<PluginLibrary>();
        plugins = std::make_unique<PluginHost> (engine, project, *pluginLibrary, boardController);
        plugins->onMessage = [this] (const juce::String& m) { showError (m); };
        plugins->onEdited = [this] { edited(); };
        boardController.applyStartupPlugins();   // the default sound's plugins, now that the rack exists
        transportBar.onPlugins = [this] { plugins->showManager(); };
        pluginLibrary->scanner->start (false);
        serviceHistory();
    }

    setSize (1440, 900);
    startTimerHz (30);
}

MainComponent::~MainComponent()
{
    stopTimer();
    updates.reset();
    reconnect.reset();
    deviceSaver.reset();
    saveSettings();
    if (settingsWindow != nullptr) delete settingsWindow.getComponent();
    if (midiWindow != nullptr) delete midiWindow.getComponent();
    if (metronomeWindow != nullptr) delete metronomeWindow.getComponent();
    if (mixerWindow != nullptr) delete mixerWindow.getComponent();
    exporter.reset();
    plugins.reset();   // after the mixer (its plugin section), before the device closes
    if (pluginLibrary != nullptr)
        pluginLibrary->scanner.reset();
    deviceManager.removeChangeListener (this);
    deviceManager.removeAudioCallback (this);
    deviceManager.closeAudioDevice();
    juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
}

//==============================================================================
void MainComponent::initialiseAudio()
{
    std::unique_ptr<juce::XmlElement> saved;
    if (settings.audioDeviceState.isNotEmpty())
        saved = juce::parseXML (settings.audioDeviceState);

    const auto error = deviceManager.initialise (kMaxDeviceChannels, 8, saved.get(), true);
    if (error.isNotEmpty())
        statusMessage = "Audio: " + error;

    if (saved == nullptr)
        chooseDefaultDevice();

    deviceManager.addChangeListener (this);
    // every device change (type, device, rate, buffer, enabled channels) is saved once it settles
    deviceSaver = std::make_unique<audio::DeviceStateSaver> (deviceManager, [this] { saveSettings(); });
    deviceManager.addAudioCallback (this);
    updateChannelNames();

    // the chosen interface (also one absent at app start) is reopened, with the setup it ran
    // with, when it drops off and comes back; never while the player is in Audio Settings
    audio::AudioReconnect::Hooks hooks;
    hooks.heartbeat = [this] { return (uint64_t) engine.transport().blocksProcessed.load (std::memory_order_relaxed); };
    hooks.paused = [this] { return settingsWindow != nullptr; };
    hooks.message = [this] (const juce::String& m)
    {
        updateChannelNames();   // the device's change message may still be on its way
        deviceStatus.reconnect (m);
    };
    reconnect = std::make_unique<audio::AudioReconnect> (deviceManager, std::move (hooks));
}

void MainComponent::chooseDefaultDevice()
{
   #if JUCE_WINDOWS
    // Prefer ASIO (e.g. Focusrite Scarlett), then WASAPI exclusive, then shared WASAPI.
    bool done = false;
    for (auto* type : deviceManager.getAvailableDeviceTypes())
    {
        if (type->getTypeName() == "ASIO")
        {
            type->scanForDevices();
            if (! type->getDeviceNames().isEmpty())
            {
                deviceManager.setCurrentAudioDeviceType ("ASIO", true);
                done = deviceManager.getCurrentAudioDevice() != nullptr;
            }
        }
    }
    if (! done)
    {
        deviceManager.setCurrentAudioDeviceType ("Windows Audio (Exclusive Mode)", true);
        if (deviceManager.getCurrentAudioDevice() == nullptr)
            deviceManager.setCurrentAudioDeviceType ("Windows Audio", true);
    }
   #endif

    if (auto error = audio::configureLowLatency (deviceManager, 0.0, true); error.isNotEmpty())
        showError (error);
}

void MainComponent::updateChannelNames()
{
    juce::StringArray ins, outs;
    juce::BigInteger activeInputs;
    if (auto* d = deviceManager.getCurrentAudioDevice())
    {
        ins = d->getInputChannelNames();
        outs = d->getOutputChannelNames();
        activeInputs = d->getActiveInputChannels();
    }
    grid.setChannelNames (ins, outs, activeInputs);
    songView.setChannelNames (ins, outs, activeInputs);
    deviceInputNames = ins;
    deviceActiveInputs = activeInputs;
    applyDeviceInputs();
    applyDeviceMetronomeRoutes();
}

void MainComponent::applyDeviceInputs()
{
    // the app-open project's fresh tracks follow the remembered input on this device (track 1
    // too when the device opens late); a board input this device lacks or has disabled moves
    // nothing and is reported (deviceStatus: with an interface lost or clips converted); tracks
    // not in use wait on the board input. A duplicate waiting for its grid change keeps the
    // input it copied: this waits for it (timerCallback runs it once pendingMixerTrack clears).
    if (snapshotMode)
        return;
    if (pendingMixerTrack >= 0)
    {
        deviceInputsPending = true;
        return;
    }
    deviceInputsPending = false;
    ProjectIO::applyDeviceTrackInput (engine, newTrackInput(), freshTracksFollowInput,
                                      [this] (TrackInput input) { return inputUsable (input); });
    deviceStatus.deviceChanged();
}

bool MainComponent::inputUsable (TrackInput input) const
{
    // no device yet: trust it; otherwise it must exist and be enabled
    return deviceInputNames.isEmpty()
           || inputRouteAvailable (deviceInputNames, deviceActiveInputs, input.channel, input.stereo);
}

TrackInput MainComponent::newTrackInput() const
{
    return settings.newTrackInput (engine.boardInput(), [this] (TrackInput input) { return inputUsable (input); });
}

void MainComponent::trackInputChosen (int channel, bool stereo)
{
    const TrackInput input { channel, stereo };
    if (! input.valid())
        return;
    // The board input as it is after the choice is what the next fresh project (app open, New
    // project) starts its Input FX on: a pick that moved the board (the Input FX strip's menu, the
    // board's only track) changes it; a microphone picked on a second track does not. The tracks
    // not in use stay on the board input.
    settings.lastTrackInput = engine.boardInput();
    freshTracksFollowInput = false;
    if (pendingMixerTrack < 0)
        ProjectIO::setNewTrackInput (engine, engine.transport().numTracks.load(), engine.boardInput());
    saveSettings();
}

void MainComponent::applyDeviceMetronomeRoutes()
{
    if (! selectDeviceMetronomeRoutes())
        return;
    for (int i = 0; i < kMetronomeRouteCount; ++i)
        engine.postMetronomeRoute (i, settings.metronomeRoutes[(size_t) i]);
}

void MainComponent::storeMetronomeRoute (int index, MetronomeRoute route)
{
    // store the edit for the device it was made on, even when the device-change message
    // that switches the settings to that device has not arrived yet
    selectDeviceMetronomeRoutes();
    settings.setMetronomeRoute (index, route);
    saveSettings();
}

bool MainComponent::selectDeviceMetronomeRoutes()
{
    auto* device = deviceManager.getCurrentAudioDevice();
    if (device == nullptr)
        return false;

    const auto name = device->getName();
    const auto identity = device->getTypeName() + ":" + name;
    const auto channels = device->getOutputChannelNames().size();
    int first = 0;
    if (name.containsIgnoreCase ("Scarlett 18i20")) first = 6;
    if (name.containsIgnoreCase ("Scarlett 8i8")) first = 2;
    if (! settings.hasMetronomeRoutes && settings.metronomeOutput >= 0)
        first = settings.metronomeOutput;
    if (first >= channels)
        first = 0;

    auto defaults = defaultMetronomeRoutes (first);
    defaults[0].channels = first + 1 < channels ? 2 : 1;
    settings.selectMetronomeRoutes (identity, defaults);
    return true;
}

void MainComponent::changeListenerCallback (juce::ChangeBroadcaster*)
{
    updateChannelNames();   // the save follows from deviceSaver once the change settles
}

//==============================================================================
void MainComponent::audioDeviceIOCallbackWithContext (const float* const* inputs, int numInputs,
                                                      float* const* outputs, int numOutputs, int numSamples,
                                                      const juce::AudioIODeviceCallbackContext&)
{
    engine.process (inputs, numInputs, outputs, numOutputs, numSamples);
}

void MainComponent::audioDeviceAboutToStart (juce::AudioIODevice* device)
{
    std::vector<int> ins, outs;
    const auto inBits = device->getActiveInputChannels();
    const auto outBits = device->getActiveOutputChannels();
    for (int i = 0; i <= inBits.getHighestBit(); ++i)
        if (inBits[i]) ins.push_back (i);
    for (int i = 0; i <= outBits.getHighestBit(); ++i)
        if (outBits[i]) outs.push_back (i);

    const auto oldRate = engine.getSampleRate();
    engine.prepare (device->getCurrentSampleRate(), device->getCurrentBufferSizeSamples(), (int) ins.size(), (int) outs.size());
    ProjectIO::deviceRateChanged (engine, oldRate);
    engine.setChannelMaps (ins, outs);

    Command c;
    c.type = Command::Type::SetDeviceLatency;
    c.i64 = device->getInputLatencyInSamples();
    c.channels = device->getOutputLatencyInSamples();
    c.value = device->getCurrentBufferSizeSamples();
    engine.post (c);
}

void MainComponent::audioDeviceStopped()
{
    engine.audioStopped();
}

//==============================================================================
juce::String MainComponent::latencyShort() const
{
    if (reconnect != nullptr)
        if (const auto lost = reconnect->lostName(); lost.isNotEmpty())
            return "Reconnecting " + lost;   // (a dead driver object still reports a rate)
    auto* d = deviceManager.getCurrentAudioDevice();
    if (d == nullptr || d->getCurrentSampleRate() <= 0)
        return "No audio device";
    const auto sr = d->getCurrentSampleRate();
    const auto rt = (d->getInputLatencyInSamples() + d->getOutputLatencyInSamples()) * 1000.0 / sr;
    return juce::String (rt, 1) + " ms driver round trip  " + d->getName() + "  "
           + juce::String (d->getCurrentBufferSizeSamples()) + " @ " + juce::String (sr / 1000.0, 1) + " kHz";
}

void MainComponent::convertClipsAfterRateChange()
{
    const bool unsaved = engine.clipRateChange.pending() && updateSession().unsaved;
    juce::String err;
    const auto from = ProjectIO::convertClips (engine, project, err);
    if (! from)
        return;
    if (unsaved)
        edited();   // (the history starts again from the converted loops, which are no more saved than they were)
    song.rescale (engine.getSampleRate() / *from);
    deviceStatus.clipRate (err.isEmpty() ? "Sample rate changed: clips converted from " + juce::String (*from / 1000.0, 1) + " to "
                                               + juce::String (engine.getSampleRate() / 1000.0, 1) + " kHz"
                                         : "Sample rate change: " + err.trim());
}

void MainComponent::timerCallback()
{
    engine.service();
    engine.song().collectGarbage();
    song.serviceRecording();   // finished takes become items
    MidiTakes::service (engine, project);   // instrument takes' MIDI follows its loops
    for (Engine::SongPadEvent pad; engine.pollSongPad (pad);)
        handleSongPad (pad);
    convertClipsAfterRateChange();
    handleUiRequests();
    serviceExport();
    grid.refresh();   // bind newly installed loop stacks before history and autosave
    project.takeLiveVocals (engine);   // a keyboard's knobs on a Vocoder
    if (! snapshotMode) serviceHistory();
    serviceAutosave();
    serviceEditsWait();
    if (updates != nullptr)
        updates->tick();
    if (reconnect != nullptr)
        reconnect->tick (juce::Time::getMillisecondCounterHiRes());

    const auto latencyText = latencyShort();

    // an FBV that sends what no mapping knows is not on the LoopMind preset: a status-bar
    // hint, never a dialog
    if (const auto unmapped = midiRouter.getUnmappedFbvCount(); unmapped != unmappedFbvSeen)
    {
        unmappedFbvSeen = unmapped;
        showError (fbvPresetHintText());
    }

    // the board mode (tap FUNCTION 2) shows its view; it and the A-D mode and page survive a restart
    if (engine.fbv().mode() != shownMode)
        showModeView();
    if (! snapshotMode && engine.fbv().mode() != settings.boardMode)
    {
        settings.boardMode = engine.fbv().mode();
        saveSettings();
    }
    if (const auto press = engine.pressMode(); ! snapshotMode && press != settings.pressMode)
    {
        settings.pressMode = press;   // LoopMind > Board, or a control mapped to TogglePressMode
        saveSettings();
    }
    if (const auto switches = engine.boardSwitches();
        ! snapshotMode && (switches.trackPage != settings.boardTrackPage || switches.scenePage != settings.boardScenePage))
    {
        settings.boardTrackPage = switches.trackPage;
        settings.boardScenePage = switches.scenePage;
        saveSettings();
    }

    if (const auto pages = engine.fcbPages();
        ! snapshotMode && (pages.trackPage != settings.fcbTrackPage || pages.scenePage != settings.fcbScenePage))
    {
        settings.fcbTrackPage = pages.trackPage;   // the FCB1010's switch 5 / 10
        settings.fcbScenePage = pages.scenePage;
        saveSettings();
    }
    if (const auto scenes = engine.sceneSwitch(); ! snapshotMode && scenes != settings.sceneSwitch)
    {
        settings.sceneSwitch = scenes;   // TAP in LOOPER, or an FCB / keyboard control
        grid.refreshSceneSwitch();
        saveSettings();
    }

    if (const auto count = engine.fbv().overlayRequests(); count != boardRequests)
    {
        if ((count - boardRequests) % 2 != 0)
            toggleBoard();
        boardRequests = count;
    }
    if (const auto count = engine.fbv().fxRequests(); count != fxRequests)
    {
        showError ("FBV action unavailable for this FX stack");
        fxRequests = count;
    }
    if (++keyboardScanTicks >= 15)
    {
        keyboardScanTicks = 0;
        attachKeyboards();
    }
    // a control or pads learned from the keyboard: remember it
    if (const auto v = engine.keyboardHub().getConfigVersion(); v != keyboardConfigSeen)
    {
        keyboardConfigSeen = v;
        saveSettings();
    }
    // which map (preset) a keyboard is on: shown briefly when its controls first arrive and when it
    // changes (longer while it is not recognised: what to do about it)
    for (int p = 0; p < KeyboardHub::kMaxKeyDevices; ++p)
    {
        auto& hub = engine.keyboardHub();
        if (const auto v = hub.getMapStatusVersion (p); v != keyboardMapSeen[(size_t) p])
        {
            keyboardMapSeen[(size_t) p] = v;
            if (const auto text = hub.mapStatus (p); text.isNotEmpty() && hub.getDevice (p) != 0 && hub.hasControlArrived (p))
            {
                statusMessage = text;
                statusUntil = juce::Time::getMillisecondCounterHiRes() + (hub.isMapRecognised (p) ? 3000.0 : 8000.0);
            }
        }
    }
    const bool tunerActive = engine.fbv().tunerActive();
    if (tuner.isVisible() != tunerActive)
    {
        tuner.setVisible (tunerActive);
        if (tunerActive) tuner.toFront (false);
    }

    // messages (and record-buffer trouble while it lasts) pop up under the top bar
    juce::String message;
    if (juce::Time::getMillisecondCounterHiRes() < statusUntil)
        message = statusMessage;
    else if (engine.didPoolAllocationFail())
        message = "Not enough memory for record buffers - lower the max loop length in Audio / Settings";
    else if (engine.transport().poolStarved.load())
        message = "Waiting for a free record buffer - the armed slot starts recording as soon as one is ready";
    if (message != toast.getText() || message.isNotEmpty() != toast.isVisible())
    {
        toast.setText (message, juce::dontSendNotification);
        toast.setVisible (message.isNotEmpty());
        layoutToast();
    }

    const auto& input = engine.appMode() == AppMode::Song ? engine.songTrackParams (engine.selectedSongTrack()).inputMeter
                                                            : engine.trackParams (engine.transport().selectedTrack.load()).inputMeter;
    transportBar.refresh (deviceManager.getCpuUsage(), engine.takePeakLoad(), engine.overloadCount(), latencyText, midiRouter.getSummary(),
                          ! midiRouter.isAnyWantedDisconnected() && ! midiRouter.getWantedNames().isEmpty(),
                          juce::jmax (input.peakLeft.load(), input.peakRight.load()));
    const auto track = engine.transport().selectedTrack.load(), scene = engine.transport().selectedScene.load();
    if (engine.appMode() == AppMode::Song)
    {
        const auto targets = engine.songPerformanceMask();
        const auto count = std::popcount (targets);
        const auto first = std::countr_zero (targets);
        const auto label = engine.songRecordStatus().requested ? " tracks recording" : " tracks armed";
        transportBar.setTargetName (count > 1 ? juce::String (count) + label
                                             : song.numTracks() > 0 ? song.trackName (first) : juce::String ("New track"));
    }
    else
        transportBar.setTargetName (project.trackNames[(size_t) track] + " / " + project.sceneNames[(size_t) scene]);
    if (panes.isPaneShown (Pane::Looper) && panes.isPaneShown (Pane::Song))
    {
        const auto state = engine.slotStatus (track, scene).getState();
        panes.setActionEnabled (Pane::Looper, state == ClipState::Playing || state == ClipState::Stopped);
        panes.setActionEnabled (Pane::Song, songView.selection().size() == 1);
    }
    if (! (gridTracks == engine.trackSlots()) || gridScenes != engine.transport().numScenes.load())
        layoutGrid();
    boardStrip.refresh();
    if (performRack.isVisible())
        performRack.refresh();
    const bool switchesVisible = footerHeight() > 0;
    const bool pedals = switchesVisible && rackHeight() > 0 && engine.fbv().mode() == BoardMode::Pedalboard;
    if (performPedals.isVisible() != pedals || boardStrip.isVisible() != (switchesVisible && ! pedals))
        resized();

    if (juce::Component::getCurrentlyFocusedComponent() == nullptr && isShowing()
         && juce::ModalComponentManager::getInstance()->getNumModalComponents() == 0)
        grabKeyboardFocus();
}

void MainComponent::showError (const juce::String& message)
{
    statusMessage = message;
    statusUntil = juce::Time::getMillisecondCounterHiRes() + 5000.0;
}

//==============================================================================
bool MainComponent::keyPressed (const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();
    const auto code = key.getKeyCode();
    const auto ch = juce::CharacterFunctions::toUpperCase (key.getTextCharacter());

    if (engine.appMode() == AppMode::Song && mods.isCtrlDown() && mods.isAltDown() && code == 'L'
        && dynamic_cast<juce::TextInputTarget*> (getCurrentlyFocusedComponent()) == nullptr)
    {
        songView.toggleLoop();
        return true;
    }

    if (mods.isCommandDown())
    {
        // Record and the track arm buttons leave keyboard focus where it was.
        const auto* focused = getCurrentlyFocusedComponent();
        if (engine.appMode() == AppMode::Song
            || (focused != nullptr && (songView.owns (focused) || stemEditor.isParentOf (focused) || focused == &stemEditor)))
        {
            if (code == 'C' || code == 'V') return false;   // Copy loop / Paste loop belong to Loops
        }
        // Copy loop / Paste loop on the selected cell (Loops)
        if (code == 'C' && ! mods.isShiftDown() && ! mods.isAltDown()) { grid.copySelectedLoop(); return true; }
        if (code == 'V' && ! mods.isShiftDown() && ! mods.isAltDown()) { grid.pasteToSelectedLoop(); return true; }
        if (code == 'Z' || code == 'Y')
        {
            if (dynamic_cast<const juce::TextInputTarget*> (focused)) return false;
            undoProject (code == 'Y' || mods.isShiftDown());
            return true;
        }
        if (code == 'S') { saveProject (mods.isShiftDown()); return true; }
        if (code == 'O') { openProject(); return true; }
        if (code == 'N') { newProject(); return true; }
        if (code == ',') { showSettings(); return true; }
        return false;
    }

    if (code == juce::KeyPress::escapeKey && tuner.isVisible()) { postAction (Action::DismissTuner); return true; }
    if (code == juce::KeyPress::escapeKey && board.isVisible()) { board.setVisible (false); return true; }
    if (ch == 'X' && ! mods.isAnyModifierKeyDown())
    {
        if (! isMixerToggleKey (key))
            return false;
        if (mixerWindow != nullptr && mixerWindow->isVisible())
            mixerWindow->setVisible (false);
        else
            showMixer();
        return true;
    }
    if (code == juce::KeyPress::tabKey && ! mods.isAnyModifierKeyDown())
    {
        if (dynamic_cast<juce::TextInputTarget*> (getCurrentlyFocusedComponent()) != nullptr)
            return false;
        setBoardMode (otherBoardMode (engine.fbv().mode()));
        return true;
    }
    if (boardKeyPressed (key)) return true;
    if (ch == 'B') { toggleBoard(); return true; }
    if (code == juce::KeyPress::F8Key) { togglePane (Pane::Keys); return true; }
    if (code == juce::KeyPress::F6Key) { togglePane (Pane::Looper); return true; }
    if (code == juce::KeyPress::F7Key) { togglePane (Pane::Pedalboard); return true; }
    if (code == juce::KeyPress::F9Key) { showMixer(); return true; }
    if (code == juce::KeyPress::F10Key) { togglePane (Pane::Song); return true; }
    if (code == juce::KeyPress::F11Key) { togglePane (Pane::Edit); return true; }
    if (code == juce::KeyPress::F12Key) { setAppMode (engine.appMode() != AppMode::Song); return true; }
    if (code == juce::KeyPress::F5Key) { cycleArrangement(); return true; }
    if (engine.appMode() == AppMode::Song)
    {
        if (code == juce::KeyPress::homeKey)                { songView.homePressed(); return true; }
        // The Song arm buttons keep focus on the previous control. A Delete
        // that didn't reach the timeline must never fall through to ClearSlot.
        if (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey)
        {
            if (panes.isPaneShown (Pane::Song))
                songView.keyPressed (key);
            return true;
        }
        if (code == juce::KeyPress::spaceKey || ch == 'P') { songView.togglePlay(); return true; }
        if (code == juce::KeyPress::escapeKey)              { engine.song().stop(); return true; }

        if (ch == 'R')                                      { songRecordToggle(); return true; }
    }
    if (code == juce::KeyPress::spaceKey)       { postAction (Action::Cycle); return true; }
    if (code == juce::KeyPress::escapeKey)      { postAction (Action::StopAll); return true; }
    if (code == juce::KeyPress::upKey)          { postAction (Action::PrevTrack); return true; }
    if (code == juce::KeyPress::downKey)        { postAction (Action::NextTrack); return true; }
    if (code == juce::KeyPress::leftKey)        { postAction (Action::PrevScene); return true; }
    if (code == juce::KeyPress::rightKey)       { postAction (Action::NextScene); return true; }
    if (code == juce::KeyPress::returnKey)      { postAction (Action::LaunchScene); return true; }
    if (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey)
    {
        const auto& ts = engine.transport();
        project.clipNames[(size_t) ts.selectedTrack.load()][(size_t) ts.selectedScene.load()] = {};
        postAction (Action::ClearSlot);
        return true;
    }
    if (ch == 'S') { postAction (Action::StopTrack); return true; }
    if (ch == 'C') { postAction (Action::ToggleMetronome); return true; }
    if (ch == 'T') { postAction (Action::TapTempo); return true; }
    if (ch == 'E') { postAction (Action::ToggleExpressionTarget); return true; }
    if (ch == 'P')
    {
        Command c;
        c.type = engine.transport().running.load() ? Command::Type::StopAll : Command::Type::TransportPlay;
        engine.post (c);
        return true;
    }
    if (ch >= '1' && ch <= '8' && ! mods.isAnyModifierKeyDown()
        && dynamic_cast<juce::TextInputTarget*> (getCurrentlyFocusedComponent()) == nullptr)
    {
        const auto track = (int) (ch - '1');
        for (const auto& held : heldBoardKeys)
            if (held.track == track) return true;
        Command press;
        press.type = Command::Type::TrackButton;
        press.track = track;
        press.flag = true;
        engine.post (press);
        heldBoardKeys.push_back ({ code, BoardSlot::None, track });
        return true;
    }
    return false;
}

bool MainComponent::boardKeyPressed (const juce::KeyPress& key)
{
    if (key.getModifiers().isAnyModifierKeyDown()
        || dynamic_cast<juce::TextInputTarget*> (getCurrentlyFocusedComponent()) != nullptr)
        return false;
    const auto character = (uint32_t) key.getTextCharacter();
    const auto code = key.getKeyCode();

    if (character == (uint32_t) BoardKeys::kPedalDown || character == (uint32_t) BoardKeys::kPedalUp)
    {
        const auto& fbv = engine.fbv();
        const auto now = juce::roundToInt (fbv.pedalPosition() * 127.0f);
        const auto step = character == (uint32_t) BoardKeys::kPedalUp ? BoardKeys::kPedalStep : -BoardKeys::kPedalStep;
        sendBoardSlot (BoardKeys::pedalSlot (fbv.pedalWah()), juce::jlimit (0, 127, now + step));
        return true;
    }

    const auto slot = BoardKeys::slotForKey (character);
    if (slot == BoardSlot::None)
        return false;
    for (const auto& held : heldBoardKeys)
        if (held.slot == slot)
            return true;   // key repeat: the switch is still down
    heldBoardKeys.push_back ({ code, slot });
    sendBoardSwitch (slot, true);
    return true;
}

bool MainComponent::keyStateChanged (bool)
{
    const auto before = heldBoardKeys.size();
    releaseBoardKeys (false);
    return heldBoardKeys.size() != before;
}

void MainComponent::focusLost (FocusChangeType)
{
    releaseBoardKeys (true);   // a key let go in another window must not leave a switch held
}

void MainComponent::releaseBoardKeys (bool all)
{
    for (auto it = heldBoardKeys.begin(); it != heldBoardKeys.end();)
    {
        if (all || ! juce::KeyPress::isKeyCurrentlyDown (it->keyCode))
        {
            if (it->track >= 0)
            {
                Command release;
                release.type = Command::Type::TrackButton;
                release.track = it->track;
                engine.post (release);
            }
            else
                sendBoardSwitch (it->slot, false);
            it = heldBoardKeys.erase (it);
        }
        else
            ++it;
    }
}

void MainComponent::sendBoardSlot (BoardSlot slot, int value)
{
    uint8_t data[3] {};
    if (const auto size = BoardKeys::message (BoardKeys::bindingFor (engine.mapping(), slot), value, data); size > 0)
        engine.pushMidi (data, size);
}

void MainComponent::sendBoardSwitch (BoardSlot slot, bool down)
{
    // one click (or key) is one press, for a toggle CC as for a momentary one (BoardKeys::Switches)
    uint8_t data[3] {};
    if (const auto size = boardSwitches.message (slot, BoardKeys::bindingFor (engine.mapping(), slot), down, data); size > 0)
        engine.pushMidi (data, size);
}

//==============================================================================
void MainComponent::showSettings()
{
    if (settingsWindow != nullptr)
    {
        settingsWindow->toFront (true);
        return;
    }

    auto* panel = new SettingsPanel (deviceManager, engine, midiRouter);
    panel->setSize (860, 820);
    panel->onCalibrationChanged = [this] (double ms)
    {
        Command c;
        c.type = Command::Type::SetCalibration;
        c.value = ms;
        engine.post (c);
        settings.calibrationMs = ms;
        saveSettings();
    };
    panel->onFeedbackChanged = [this] (double fb)
    {
        Command c;
        c.type = Command::Type::SetFeedback;
        c.value = fb;
        engine.post (c);
        settings.feedback = fb;
    };
    panel->onMuteTimingChanged = [this] (MuteTiming timing)
    {
        settings.muteTiming = timing;
        saveSettings();
    };
    panel->onRecordHoldChanged = [this] (double seconds)
    {
        settings.recordHoldSeconds = seconds;
        saveSettings();
    };
    panel->onSceneSwitchChanged = [this] (SceneSwitch value)
    {
        settings.sceneSwitch = value;
        grid.refreshSceneSwitch();
        saveSettings();
    };
    panel->onMaxClipSecondsChanged = [this] (double s)
    {
        engine.setMaxClipSeconds (s);
        settings.maxClipSeconds = s;
    };
    juce::DialogWindow::LaunchOptions o;
    o.content.setOwned (panel);
    o.dialogTitle = "LoopMind - Audio / Settings";
    o.dialogBackgroundColour = Palette::background;
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = true;
    o.resizable = true;
    settingsWindow = o.launchAsync();
}

void MainComponent::showMidiPanel()
{
    if (midiWindow != nullptr)
    {
        midiWindow->toFront (true);   // already open: never restart what the user is doing there
        return;
    }

    auto* panel = new MidiLearnPanel (engine);
    panel->setSize (1180, 760);
    panel->onMappingChanged = [this] { saveSettings(); };

    juce::DialogWindow::LaunchOptions o;
    o.content.setOwned (panel);
    o.dialogTitle = "LoopMind - MIDI learn / FBV Shortboard";
    o.dialogBackgroundColour = Palette::background;
    o.escapeKeyTriggersCloseButton = true;
    o.useNativeTitleBar = true;
    o.resizable = true;
    midiWindow = o.launchAsync();
}

void MainComponent::showMetronome()
{
    if (metronomeWindow != nullptr)
    {
        metronomeWindow->toFront (true);
        return;
    }
    auto* panel = new MetronomePanel (engine, deviceManager);
    panel->onRouteChanged = [this] (int index, MetronomeRoute route) { storeMetronomeRoute (index, route); };

    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned (panel);
    options.dialogTitle = "LoopMind Metronome";
    options.dialogBackgroundColour = Palette::background;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    metronomeWindow = options.launchAsync();
}

bool MainComponent::isMixerToggleKey (const juce::KeyPress& key)
{
    if (juce::CharacterFunctions::toUpperCase (key.getTextCharacter()) != 'X'
        || key.getModifiers().isAnyModifierKeyDown())
        return false;
    auto* focused = juce::Component::getCurrentlyFocusedComponent();
    return dynamic_cast<juce::TextInputTarget*> (focused) == nullptr;
}

void MainComponent::showMixer()
{
    const bool multitrack = engine.appMode() == AppMode::Song;
    openMixer (multitrack ? MixerStripKind::SongTrack : MixerStripKind::Track,
               multitrack ? engine.selectedSongTrack() : engine.transport().selectedTrack.load(), false);
}

void MainComponent::openMixer (MixerStripKind kind, int index, bool stackOnly)
{
    const int minWidth = stackOnly ? 380 : 704;
    const int minHeight = stackOnly ? 360 : 510;
    const auto title = stackOnly ? "LoopMind FX" : "LoopMind Mixer";
    const auto available = juce::Desktop::getInstance().getDisplays().getDisplayForRect (getScreenBounds());
    auto& bounds = stackOnly ? stackBounds : fullMixerBounds;
    if (bounds.isEmpty())
        bounds = getScreenBounds().withSizeKeepingCentre (stackOnly ? 444 : 1260, stackOnly ? 418 : 744);
    if (available != nullptr)
        bounds = bounds.constrainedWithin (available->userBounds.toNearestInt().reduced (12, 30));
    if (mixerWindow != nullptr)
    {
        auto* panel = static_cast<MixerPanel*> (mixerWindow->getContentComponent());
        const bool changingView = panel->isStackOnly() != stackOnly;
        if (changingView)
        {
            (stackOnly ? fullMixerBounds : stackBounds) = mixerWindow->getBounds();
            panel->setStackOnly (stackOnly);
            mixerWindow->setName (title);
            mixerWindow->setResizeLimits (minWidth, minHeight, 8192, 8192);
            mixerWindow->setBounds (bounds);
        }
        if (changingView || stackOnly || kind == MixerStripKind::Input || ! mixerWindow->isVisible())
            panel->selectStrip (kind, index);
        mixerWindow->setVisible (true);
        mixerWindow->toFront (true);
        return;
    }

    auto* panel = new MixerPanel (engine, project, deviceManager);
    panel->setStackOnly (stackOnly);
    panel->setSize (bounds.getWidth(), bounds.getHeight());
    panel->selectStrip (kind, index);
    panel->onAudioSettings = [this] { showSettings(); };
    panel->onEdited = [this] { edited(); };
    panel->onStackChanged = [this] (MixerStripKind kind, int index)
    {
        project.applyFxStack (engine, kind, index);
        edited();
    };
    panel->onRecallInputPreset = [this] (const FxPreset& preset)
    {
        boardController.recallPreset (preset);
        edited();
    };
    panel->onDuplicateTrack = [this] (int t) { duplicateTrack (t); };
    panel->onClickRoute = [this] (int index, MetronomeRoute route) { storeMetronomeRoute (index, route); };
    panel->onTrackInputChosen = [this] (int channel, bool stereo) { trackInputChosen (channel, stereo); };
    panel->onSongInputChosen = [this] (int st) { song.inputChanged (st); };
    panel->onRenameSongTrack = [this] (int st, const juce::String& text) { song.renameTrack (st, text); };

    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned (panel);
    options.dialogTitle = title;
    options.dialogBackgroundColour = Palette::background;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    mixerWindow = options.create();
    mixerWindow->setResizeLimits (minWidth, minHeight, 8192, 8192);
    mixerWindow->setBounds (bounds);
    mixerKeys.onKey = [this] (const juce::KeyPress& k)
    {
        if (k.getModifiers().isCommandDown() && (k.getKeyCode() == 'Z' || k.getKeyCode() == 'Y'))
            return keyPressed (k);
        if (! isMixerToggleKey (k) || mixerWindow == nullptr)
            return false;
        mixerWindow->setVisible (false);
        return true;
    };
    mixerWindow->addKeyListener (&mixerKeys);
    mixerWindow->setVisible (true);
    mixerWindow->toFront (true);
}

void MainComponent::selectMixerTrack (int track)
{
    if (mixerWindow != nullptr)
        static_cast<MixerPanel*> (mixerWindow->getContentComponent())->selectStrip (MixerStripKind::Track, track);
}

void MainComponent::showInputFx()
{
    openMixer (MixerStripKind::Input, 0, false);
}

void MainComponent::duplicateTrack (int track)
{
    int created = -1;
    juce::String error;
    if (! ProjectIO::duplicateTrack (engine, project, track, created, error))
    {
        showError (error);
        return;
    }
    edited();
    pendingMixerTrack = created;   // the strip appears once the engine applied the grid change
    showError ("Track " + juce::String (created + 1) + " has " + project.trackNames[(size_t) (track)]
               + "'s settings and is ready to record");
}

void MainComponent::handleUiRequests()
{
    // preset recall and bank steps on the input chain; duplicate requests come back here
    boardController.update ([this] (const Engine::UiRequest& request)
    {
        if (request.action == Action::ToggleSongLoop)
            songView.toggleLoop();
        else if (request.action == Action::DuplicateTrack)
            duplicateTrack (request.track);
        else if (request.effect == Engine::kPadsTrackEffect)
            createPadsTrack (request.done);
    });

    if (pendingMixerTrack >= 0 && engine.trackUsed (pendingMixerTrack))   // (it may be a gap below the last track)
    {
        selectMixerTrack (pendingMixerTrack);
        pendingMixerTrack = -1;
    }
    if (deviceInputsPending && pendingMixerTrack < 0)
        applyDeviceInputs();   // a device change that came while a duplicate was pending
}

void MainComponent::createPadsTrack (bool canCreate)
{
    // a pad was hit with no pads track: the pads are their own instrument, so make one (it
    // plays from the next hit on) and keep the selection where it was, so the Keys view and
    // the keys' instrument stay as they are
    if (! canCreate)
    {
        engine.keyboardHub().padsTrackRequestDone();
        showError ("All " + juce::String (kMaxTracks) + " tracks are in use: the pads play the keys' instrument");
        return;
    }
    if (engine.keyboardHub().isPadsTrackRequestPending() == false)
        return;
    const auto previous = engine.transport().selectedTrack.load();
    int created = -1;
    juce::String error;
    if (! InstrumentTracks::addInstrumentTrack (engine, project, InstrumentPresets::defaultPadsIndex(), created, error))
    {
        engine.keyboardHub().padsTrackRequestDone();
        showError (error);
        return;
    }
    if (previous != created)
    {
        Command select;
        select.type = Command::Type::Select;
        select.track = previous;
        select.scene = engine.transport().selectedScene.load();
        engine.post (select);
    }
    edited();
    pendingMixerTrack = -1;
    showError ("New pads track: Drums + Heavy Bass (pad bank A drums, bank B bass). Hit a pad again.");
}

void MainComponent::showAbout()
{
    auto* panel = new AboutPanel (settings.updateAutoCheck,
                                  [this] { if (updates != nullptr) updates->checkNow(); },
                                  [this] (bool on) { settings.updateAutoCheck = on; saveSettings(); });
    panel->setSize (520, 400);
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned (panel);
    options.dialogTitle = "About LoopMind";
    options.dialogBackgroundColour = Palette::background;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.launchAsync();
}

void MainComponent::toggleBoard()
{
    const bool open = ! board.isVisible();
    board.setVisible (open);
    if (open)
    {
        board.toFront (false);
        if (tuner.isVisible())
            tuner.toFront (false);
    }
}

void MainComponent::setBoardMode (BoardMode mode)
{
    engine.setBoardMode (mode);
    showModeView();
    if (! snapshotMode && settings.boardMode != mode)
    {
        settings.boardMode = mode;
        saveSettings();
    }
}

void MainComponent::setAppMode (bool songMode, bool announce)
{
    const auto mode = songMode ? AppMode::Song : AppMode::Loop;
    if (const auto status = engine.songRecordStatus (); mode != engine.appMode() && (status.active || status.requested))
        engine.stopSongRecord();   // a take never outlives the mode it was started in
    engine.setAppMode (mode);
    song.selectTrack (song.selectedTrack());
    // Only an explicit mode switch reveals its target. Restoring the saved mode on
    // launch must not add Song to a saved Studio or Perform layout.
    if (announce)
        revealTarget();
    if (! snapshotMode && settings.songMode != songMode)
    {
        settings.songMode = songMode;
        saveSettings();
    }
    if (announce)
        showError (songMode ? "Play, Record and the board's A-D now control Multitrack"
                            : "Play, Record and the board's A-D now control Loops");
    panes.setActiveEdge (songMode ? Pane::Song : Pane::Looper, songMode ? Palette::recording : Palette::playing);
    songView.repaint();
    boardStrip.refresh();
}

void MainComponent::followWork (WorkFocus focus)
{
    AppModeState state;
    state.songMode = engine.appMode() == AppMode::Song;
    const auto take = engine.songRecordStatus();
    state.songTakeRunning = take.active;
    state.songTakeRequested = take.requested;
    const auto& ts = engine.transport();
    state.loopRecording = ts.countingIn.load();
    for (int t = 0; t < kMaxTracks; ++t)
        for (int s = 0; s < kMaxScenes; ++s)
        {
            const auto& slot = engine.slotStatus (t, s);
            const auto clip = slot.getState();
            state.loopArmed = state.loopArmed || clip == ClipState::ArmedRecord;
            state.loopRecording = state.loopRecording || clip == ClipState::Recording || clip == ClipState::Overdubbing
                                  || slot.capturing.load();
        }
    if (const bool song = songModeAfter (state, focus); song != state.songMode)
        setAppMode (song, false);   // never with a take running: songModeAfter refuses, so nothing is stopped
}

juce::String MainComponent::checkSongClick()
{
    // The switch in the Multitrack's click row pressed for real: it stays in one place, needs no click
    // track to be there, and leaves the loops' click alone; level and M show only while it is on.
    juce::StringArray errors;
    setVisible (true);
    const auto run = [this]
    {
        for (int i = 0; i < 4; ++i)
            engine.process (nullptr, 0, nullptr, 0, 128);
        timerCallback();
        for (int i = 0; i < 3; ++i)
            songView.refreshNow();   // the headers and the click's row follow every third tick
    };
    auto& row = songView.songClickRow();
    auto& button = row.onOffSwitch();
    const auto reachable = [this] (juce::Component& c)
    {
        return getComponentAt (getLocalPoint (&c, c.getLocalBounds().getCentre())) == &c;
    };
    const auto expectState = [&] (const juce::String& when, bool on, bool heard)
    {
        run();
        if (engine.songClickEnabled() != on || engine.songClickOn() != heard || button.getToggleState() != on
            || row.muteButton().getToggleState() == heard)
            errors.add (when + ": the click is not " + (heard ? "heard" : on ? "muted" : "off"));
        if (reachable (row.levelSlider()) != on || reachable (row.muteButton()) != on)
            errors.add (when + (on ? ": no level or M" : ": level or M still there"));
        if (! reachable (button))
            errors.add (when + ": the switch is unreachable");
        if (engine.transport().metronomeOn.load())
            errors.add (when + ": the loops' click came on");
    };
    const auto press = [&] (juce::Button& b)
    {
        const auto version = editVersion;
        b.setToggleState (! b.getToggleState(), juce::sendNotificationSync);
        if (editVersion == version)
            errors.add ("the project is not marked as changed");
    };
    engine.removeClickTrack();
    engine.setClickMuted (true);
    expectState ("no click track", false, false);
    const auto place = button.getBounds();
    press (button);
    expectState ("switched on", true, true);
    press (row.muteButton());
    expectState ("muted", true, false);
    press (button);
    expectState ("switched off", false, false);
    if (! engine.clickTrack().exists.load())
        errors.add ("switching off removed the loops' click track");
    press (button);
    expectState ("switched on again", true, true);
    if (button.getBounds() != place)
        errors.add ("the switch moved");
    return errors.joinIntoString ("; ");
}

juce::String MainComponent::checkSongStems()
{
    // The Multitrack's Stems button pressed for real, then two saves: the folder holds one file per
    // lane, all the same length, and follows a deleted lane.
    juce::StringArray errors;
    setVisible (true);
    const auto scratch = juce::File::getSpecialLocation (juce::File::tempDirectory)
                             .getChildFile ("LoopMindStemsTest-" + juce::Uuid().toString());
    const auto folder = project.folder;
    project.folder = scratch;
    bool pressed = false;
    for (auto* child : songView.getChildren())
        if (auto* b = dynamic_cast<juce::Button*> (child); b && b->getButtonText() == "Stems"
            && getComponentAt (getLocalPoint (b, b->getLocalBounds().getCentre())) == b && b->onClick)
        {
            b->onClick();
            pressed = b->getToggleState() && project.equalStems;
        }
    if (! pressed)
        errors.add ("Stems is unreachable");
    const auto save = [&] (int lanes, const char* what)
    {
        for (int i = 0; i < 4; ++i)
            engine.process (nullptr, 0, nullptr, 0, 128);
        timerCallback();
        saveProject (false);
        if (writer) writer->waitForThreadToExit (-1);
        serviceAutosave();
        if (! exporter)
            errors.add (juce::String (what) + ": no stems were started");
        else
            exporter->waitForThreadToExit (-1);
        serviceExport();
        const auto files = scratch.getChildFile ("Stems").findChildFiles (juce::File::findFiles, false, "*.wav");
        if (files.size() != lanes)
            errors.add (juce::String (what) + ": " + juce::String (files.size()) + " files, not " + juce::String (lanes));
        juce::WavAudioFormat wav;
        for (const auto& file : files)
        {
            const std::unique_ptr<juce::AudioFormatReader> reader (wav.createReaderFor (file.createInputStream().release(), true));
            if (reader == nullptr || reader->lengthInSamples != song.stemsEnd())
                errors.add (file.getFileName() + ": wrong length");
        }
    };
    const auto lanes = song.numTracks();
    save (lanes, "first save");
    saveProject (false);   // nothing changed
    if (writer) writer->waitForThreadToExit (-1);
    serviceAutosave();
    if (exporter)
        errors.add ("an unchanged project wrote its stems again");
    // a lane's fader is written straight to the engine: the next save must still write it, and a
    // render that waits belongs to the project it was saved from, whichever is open by then
    engine.songTrackParams (0).volume.store (0.5f);
    save (lanes, "after a fader move");
    engine.songTrackParams (0).volume.store (1.0f);
    saveProject (false);
    if (writer) writer->waitForThreadToExit (-1);
    serviceAutosave();
    engine.songTrackParams (0).volume.store (0.8f);
    saveProject (false);
    if (writer) writer->waitForThreadToExit (-1);
    serviceAutosave();
    if (stemsDue.size() != 1)
        errors.add ("a save during a render does not wait");
    const auto other = scratch.getSiblingFile (scratch.getFileName() + "-other");
    project.folder = other;
    if (exporter) exporter->waitForThreadToExit (-1);
    serviceExport();
    if (exporter) exporter->waitForThreadToExit (-1);
    serviceExport();
    if (other.exists() || stemsFolder != scratch)
        errors.add ("waiting stems went to another project");
    project.folder = scratch;
    song.removeTrack (lanes - 1);
    save (lanes - 1, "after a deleted track");
    song.undo();   // the picture shows the demo's own items
    songView.refreshNow();
    scratch.deleteRecursively();
    project.folder = folder;
    return errors.joinIntoString ("; ");
}

juce::String MainComponent::checkSongReturn()
{
    // The top bar's button, hit-tested in the window and pressed for real, then Home.
    juce::StringArray errors;
    setVisible (true);   // JUCE hit testing requires a visible root even offscreen
    const auto run = [this] (int blocks)
    {
        for (int i = 0; i < blocks; ++i)
            engine.process (nullptr, 0, nullptr, 0, 128);
        timerCallback();
        songView.refreshNow();
    };
    const auto press = [&]
    {
        for (auto* child : transportBar.getChildren())
            if (auto* b = dynamic_cast<juce::Button*> (child); b && b->getTitle() == "Stop and go to the beginning"
                && getComponentAt (getLocalPoint (b, b->getLocalBounds().getCentre())) == b && b->onClick)
            {
                b->onClick();
                run (4);
                return;
            }
        errors.add ("Stop and go to the beginning is unreachable");
    };
    const auto expectAt = [&] (int64_t at, const char* what)
    {
        if (engine.song().isPlaying() || engine.song().position() != at)
            errors.add (juce::String (what) + (engine.song().isPlaying() ? ": still playing at " : ": stopped at ")
                        + juce::String (engine.song().position()) + ", not " + juce::String (at));
    };
    const auto& item = song.items().back();
    const auto start = item.start;
    const auto items = song.items().size();
    songView.setSelection ({ item.id });
    const auto play = [&]
    {
        songView.locate (start + 24000);
        songView.togglePlay();
        run (20);
        if (! engine.song().isPlaying())
            errors.add ("Multitrack did not play");
    };
    play();
    press();
    expectAt (start, "first press");
    press();
    expectAt (0, "second press");
    play();
    keyPressed (juce::KeyPress (juce::KeyPress::homeKey));
    keyPressed (juce::KeyPress (juce::KeyPress::homeKey));   // the system's key repeat: not another press
    run (4);
    expectAt (start, "Home, held");
    keyPressed (juce::KeyPress (juce::KeyPress::homeKey));
    run (4);
    expectAt (0, "Home again");
    // a take ends as with Record, is kept, and the playhead still rests at the target
    juce::String said;
    const auto message = song.onMessage;
    song.onMessage = [&said] (const juce::String& text) { said = text; };
    songRecordToggle();
    run (200);
    const bool recorded = engine.songRecordStatus().active;
    press();
    run (200);
    song.onMessage = message;
    if (! recorded || engine.songRecordStatus().requested || song.items().size() <= items || said.startsWith ("Recording"))
        errors.add ("the take was not kept as an ordinary one (" + said + ")");
    expectAt (start, "after a take");
    song.undo();   // the picture shows the demo's own items
    songView.refreshNow();
    return errors.joinIntoString ("; ");
}

void MainComponent::songRecordToggle (int track)
{
    const auto status = engine.songRecordStatus();
    if (status.active || status.requested)
    {
        engine.stopSongRecord();   // punch out (also when the press was on another track)
        return;
    }
    if (engine.songLoopTooShortToRecord())
    {
        showError ("The loop range is too short to record (a quarter second at least)");
        return;
    }
    if (song.numTracks() == 0)
        song.addTrack();
    if (track < 0 || song.isArmed (track))
    {
        if (! song.startArmedRecording())
            showError ("Could not start Multitrack recording");
        songView.repaint();
        return;
    }
    if (track == song.numTracks())
        song.addTrack();   // the next new track: its empty switch adds and records on it
    if (track < 0 || track >= song.numTracks())
    {
        showError ("No Multitrack lane " + juce::String (track + 1) + " (add one with the buttons under the lanes)");
        return;
    }
    song.selectTrack (track);
    if (! engine.startSongRecord (track))
        showError ("Could not start recording on " + song.trackName (track));
    songView.repaint();
}

void MainComponent::handleSongPad (const Engine::SongPadEvent& pad)
{
    using Kind = Engine::SongPadEvent::Kind;
    if (pad.kind == Kind::Press)
    {
        songRecordToggle (pad.songTrack);
        return;
    }
    // hold: take that track's last take back (a take this press started or ended, or the last one recorded)
    const auto status = engine.songRecordStatus (pad.songTrack);
    if (status.active || status.requested)
    {
        engine.stopSongRecord();
        song.discardNextTake (pad.songTrack);
        showError ("Take on " + song.trackName (pad.songTrack) + " cancelled");
    }
    else if (song.undoLastTake (pad.songTrack))
        showError ("Last take on " + song.trackName (pad.songTrack) + " undone");
    else
        showError ("Nothing to undo on " + (pad.songTrack < song.numTracks() ? song.trackName (pad.songTrack) : "Track " + juce::String (pad.songTrack + 1)));
}

void MainComponent::showModeView()
{
    // A named layout stays put. The footswitches follow the board mode in any layout.
    if (const auto mode = engine.fbv().mode(); mode != shownMode)
    {
        shownMode = mode;
        auto layout = panes.getLayout();
        layout.boardModeChanged (mode);
        if (! (layout == panes.getLayout()))
            setPanes (layout);
    }
    transportBar.setPanes (panes.getLayout());
    boardStrip.refresh();   // the transport bar's mode mark follows on the next tick
}

void MainComponent::selectLayout (PanePreset preset, bool reset)
{
    auto layout = panes.getLayout();
    if (preset == PanePreset::Custom)
        layout.centreAll();
    else if (preset == PanePreset::Focus && engine.appMode() == AppMode::Song && layout.isShown (Pane::Song))
        layout.setFocus (Pane::Song);
    else
        layout.applyPreset (preset, reset);
    setPanes (layout);
}

void MainComponent::focusPane (Pane pane)
{
    auto layout = panes.getLayout();
    layout.setFocus (pane);
    setPanes (layout);
}

void MainComponent::revealTarget()
{
    const auto pane = engine.appMode() == AppMode::Song ? Pane::Song : Pane::Looper;
    if (panes.isPaneShown (pane))
        return;
    if (panes.getLayout().focused != Pane::Count)
        focusPane (pane);
    else if (panes.getLayout().preset() != PanePreset::Custom)
        selectLayout (PanePreset::Arrange);
    else
        togglePane (pane);
}

void MainComponent::togglePane (Pane pane)
{
    auto layout = panes.getLayout();
    if (! layout.toggle (pane))
    {
        showError ("One view stays on screen: show another view before hiding " + juce::String (paneName (pane)));
        return;
    }
    setPanes (layout);
}

void MainComponent::setPanes (const PaneLayout& layout)
{
    panes.setLayout (layout);
    transportBar.setPanes (layout);
    resized();   // the board strip gives the views more room when several are up
    if (layout.isShown (Pane::Keys) && tuner.isVisible())
        tuner.toFront (false);
    if (! snapshotMode && ! (settings.panes == layout))
    {
        settings.panes = layout;
        saveSettings();
    }
    if (onMinimumSizeChanged) onMinimumSizeChanged();
}

juce::Point<int> MainComponent::minimumWindowSize() const
{
    const auto& layout = panes.getLayout();
    if (! (layout.isShown (Pane::Keys) || layout.isShown (Pane::Pedalboard) || layout.isShown (Pane::Edit)))
        return { kSmallestWidth, kSmallestHeight };
    const auto wanted = panes.minimumSize();
    int height = wanted.y;
    if (! footerBoardHidden (settings.footerBoard, layout))   // the board strip takes its share of the height (footerHeight)
        height = juce::jmax (height + kSmallestFooter, height * 100 / (100 - footerPercent (layout)) + 1);
    return { juce::jmax (kSmallestWidth, wanted.x), juce::jmax (kSmallestHeight, TransportBar::kHeight + height) };
}

void MainComponent::cycleArrangement()
{
    auto layout = panes.getLayout();
    if (layout.focused != Pane::Count)
        return;   // preserve the underlying split while only one pane is shown
    layout.setArrangement ((PaneArrangement) (((int) layout.arrangement + 1) % (int) PaneArrangement::Count));
    setPanes (layout);
    showError (juce::String ("Views: ") + paneArrangementName (layout.arrangement));
}

void MainComponent::showLayoutMenu (juce::Component& target)
{
    const auto layout = panes.getLayout();
    juce::PopupMenu menu;
    menu.addSectionHeader ("Arrangement    F5");
    for (int a = 0; a < (int) PaneArrangement::Count; ++a)
        menu.addItem (10 + a, paneArrangementName ((PaneArrangement) a), true, (int) layout.arrangement == a);
    const juce::Component::SafePointer<MainComponent> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&target), [safe] (int result)
    {
        if (safe == nullptr || result == 0)
            return;
        auto l = safe->panes.getLayout();
        if (l.focused != Pane::Count || result < 10 || result >= 10 + (int) PaneArrangement::Count)
            return;
        l.setArrangement ((PaneArrangement) (result - 10));
        safe->setPanes (l);
    });
}

void MainComponent::layoutLooperPane()
{
    gridViewport.setBounds (looperPane.getLocalBounds().reduced (9, 5));
    layoutGrid();
}

void MainComponent::attachKeyboards()
{
    if (snapshotMode)
        return;
    auto& hub = engine.keyboardHub();
    for (const auto& k : midiRouter.getKeyboards())
    {
        const auto id = midiDeviceId (k.key);
        if (hub.profileOf (id) >= 0)
            continue;
        // the layout comes from the device name unless one was picked (and saved) for it
        auto saved = settings.keyboardControls.isObject() && k.key.isNotEmpty()
                         ? settings.keyboardControls.getProperty (juce::Identifier (k.key), {})
                         : juce::var();
        // a map saved under an older group key ("MiniLab37 MIDI", before role suffixes were
        // dropped from the group) belongs to the same device
        if (! saved.isObject() && k.key.isNotEmpty())
            if (auto* all = settings.keyboardControls.getDynamicObject())
                for (const auto& prop : all->getProperties())
                    if (prop.value.isObject() && MidiDuplicateFilter::deviceOf (prop.name.toString()).equalsIgnoreCase (k.key))
                    {
                        saved = prop.value;
                        break;
                    }
        const auto profile = hub.attachDevice (id, KeyboardLayouts::forDeviceName (k.name));
        if (saved.isObject())
            hub.fromVar (saved, profile);
        keyboardKeys[id] = k.key;
    }
}

void MainComponent::installInstrumentHooks()
{
    InstrumentUi::keyboards = [this]
    {
        std::vector<std::pair<juce::String, juce::String>> list;
        for (const auto& k : midiRouter.getKeyboards())
            list.emplace_back (k.key, k.name);
        return list;
    };
    InstrumentUi::lastPreset = [this]
    {
        const auto index = InstrumentPresets::indexOf (settings.lastInstrument.toRawUTF8());
        return index >= 0 ? index : InstrumentPresets::defaultIndex();
    };
    InstrumentUi::presetChosen = [this] (int index)
    {
        if (index < 0 || index >= InstrumentPresets::count())
            return;
        const auto& info = InstrumentPresets::get (index);
        if (info.engine == InstrumentEngine::Pads)   // pads have their own track: keep the keys' sound
            return;
        settings.lastInstrument = info.id;
        saveSettings();
    };
    InstrumentUi::showMessage = [this] (const juce::String& m) { showError (m); };
}

void MainComponent::checkAddTrackRoutes()
{
    // a one-track project as the app opens it, the board in LOOPER (FUNCTION 1 = + Track, A-D the tracks)
    Command reset;
    reset.type = Command::Type::ResetAll;
    engine.post (reset);
    reset.type = Command::Type::SetGridSize;
    reset.track = 1;
    reset.scene = kDefaultSceneCount;
    engine.post (reset);
    ProjectIO::resetMixer (engine);
    project = ProjectInfo();
    song.projectLoaded();
    ProjectIO::installTrackChains (engine, project);
    engine.setBoardMode (BoardMode::Loop);
    const auto run = [this] (int blocks)
    {
        for (int i = 0; i < blocks; ++i)
        {
            engine.process (nullptr, 0, nullptr, 0, 128);
            timerCallback();   // the app's own message-thread turn: BoardController::update
        }
    };
    run (1);
    boardController.projectChanged();
    boardController.loadStartupSound (true);
    run (2);

    // user plugins as the plugin host reports them: one "amp" on the input chain
    juce::var rack;
    const auto savedHooks = FxPresets::pluginHooks();
    FxPresets::pluginHooks().capture = [&rack] { return rack; };
    FxPresets::pluginHooks().apply = [&rack] (const juce::var& plugins) { rack = plugins; };
    FxPresets::pluginHooks().count = [&rack] { return rack.size(); };
    engine.postAction (Action::RecallPreset2);   // a preset on the input chain
    run (3);
    juce::Array<juce::var> amp;
    amp.add (juce::var ("plugin amp"));
    rack = amp;

    // The looper has one sound: the input chain's (docs/INPUT-FX.md). Whatever adds a track,
    // the new track is selected, monitored and records that chain; the sound itself (chain,
    // preset, plugins) is never touched.
    const auto sound = project.inputFx;
    const auto soundName = boardController.soundName();
    const auto position = boardController.presetPosition();
    juce::StringArray problems;
    if (fxStackIsDry (sound))
        problems.add ("the preset did not reach the input chain");
    const auto check = [&] (const juce::String& route, int added)
    {
        const auto& ts = engine.transport();
        const auto fail = [&] (const juce::String& what) { problems.add (route + ": " + what); };
        if (ts.numTracks.load() != added + 1)
            fail ("tracks " + juce::String (ts.numTracks.load()) + ", expected " + juce::String (added + 1));
        if (ts.selectedTrack.load() != added)
            fail ("selected track " + juce::String (ts.selectedTrack.load() + 1));
        if (! engine.trackParams (added).monitor.load())
            fail ("MON is off");
        if (! engine.recordsBoardInput (added))
            fail ("the new track does not record the input chain");
        if (! (project.inputFx == sound) || ! (boardController.liveStack() == sound))
            fail ("the input chain's sound changed");
        if (boardController.soundName() != soundName || boardController.presetPosition() != position)
            fail ("preset " + boardController.soundName() + ", expected " + soundName);
        if (rack.size() != 1)
            fail ("the input chain's plugins changed");
        if (! fxStackIsDry (project.trackFx[(size_t) added]))
            fail ("the new audio track has effects of its own");
    };
    const auto press = [this, &run] (BoardSlot slot)
    {
        sendBoardSwitch (slot, true);
        run (1);
        sendBoardSwitch (slot, false);
        run (4);
    };

    // 1. the Loops pane's "+ Track" button
    if (auto& button = grid.addTrackButton(); button.isEnabled() && button.onClick != nullptr)
    {
        button.onClick();
        run (4);
        check ("+ Track button", 1);
    }
    else
    {
        problems.add ("+ Track button: not clickable");
    }

    // 2. FUNCTION 1
    press (BoardSlot::Function1);
    check ("FUNCTION 1", 2);

    // 3. an empty track switch, with an instrument track selected: the instrument keeps its
    //    own FX, and the input chain its sound
    InstrumentTracks::chooseSlot (engine, project, 0, InstrumentPresets::indexOf ("grand"));
    run (2);
    Command select;
    select.type = Command::Type::Select;
    select.track = 0;
    select.scene = 0;
    engine.post (select);
    run (2);
    const auto keysFx = project.trackFx[0];
    press (BoardSlot::D);
    check ("empty track switch D", 3);
    if (! (project.trackFx[0] == keysFx))
        problems.add ("empty track switch D: the instrument track's FX changed");

    // 4. "-Track" through the grid's own remove path, then + Track again: the removed track leaves
    //    nothing behind, the track that stays selected is heard, and the next one is a normal new track
    if (auto& button = grid.addTrackButton(); button.isEnabled() && button.onClick != nullptr)
    {
        button.onClick();
        run (4);
        const auto removed = engine.transport().numTracks.load() - 1;
        if (removed < 1 || engine.transport().selectedTrack.load() != removed)
            problems.add ("-Track: the added track is not selected");
        grid.refresh();   // the grid's own view of the track count (the app's timer does this)
        grid.removeEmptyTrack (removed);
        run (4);
        const auto& ts = engine.transport();
        const auto kept = removed - 1;
        if (ts.numTracks.load() != removed)
            problems.add ("-Track: tracks " + juce::String (ts.numTracks.load()) + ", expected " + juce::String (removed));
        if (ts.selectedTrack.load() != kept)
            problems.add ("-Track: selected track " + juce::String (ts.selectedTrack.load() + 1));
        if (! engine.trackParams (kept).monitor.load())
            problems.add ("-Track: the remaining selected track's MON is off");
        if (engine.trackParams (removed).monitor.load())
            problems.add ("-Track: the removed track still holds MON");
        if (engine.getTrackInstrument (removed) != nullptr || ! fxStackIsDry (project.trackFx[(size_t) removed]))
            problems.add ("-Track: the removed track kept its instrument or FX");
        if (! (project.inputFx == sound) || rack.size() != 1)
            problems.add ("-Track: the input chain's sound changed");
        if (auto& again = grid.addTrackButton(); again.onClick != nullptr)
        {
            again.onClick();
            run (4);
            check ("+ Track after -Track", removed);
            if (engine.getTrackInstrument (removed) != nullptr)
                problems.add ("+ Track after -Track: the new track is an instrument track");
        }
    }
    else
    {
        problems.add ("-Track: + Track button not clickable");
    }

    // 5. The input remembered for the next session is the board input: a microphone picked on a
    //    second track leaves it, the Input FX strip's input menu changes it (settings are not
    //    saved in this mode)
    {
        const auto board = engine.boardInput();
        const TrackInput mic { board.channel + 1, false };
        int second = -1;
        for (int t = 0, n = engine.transport().numTracks.load(); t < n && second < 0; ++t)
            if (t != engine.transport().selectedTrack.load() && engine.recordsBoardInput (t))
                second = t;
        if (second < 0 || engine.countBoardTracks (engine.transport().numTracks.load()) < 2)
            problems.add ("remembered input: no second track on the board input");
        else
        {
            engine.chooseTrackInput (second, mic.channel, mic.stereo);   // as the header's input menu
            trackInputChosen (mic.channel, mic.stereo);
            if (! (engine.boardInput() == board) || ! settings.lastTrackInput || ! (*settings.lastTrackInput == board))
                problems.add ("remembered input: a microphone on a second track became the next session's board input");
            engine.moveBoardInput (mic);                                  // as the Input FX strip's menu
            trackInputChosen (mic.channel, mic.stereo);
            if (! settings.lastTrackInput || ! (*settings.lastTrackInput == mic))
                problems.add ("remembered input: the Input FX strip's choice is not remembered");
        }
    }

    FxPresets::pluginHooks() = savedHooks;
    // Invoke the second row's real context-menu action while a different row
    // is selected. The empty row is removable without a modal question.
    engine.post (Command { Command::Type::StopAll });
    run (8);
    grid.refresh();
    project.trackNames[1] = "Remove me";
    project.trackNames[2] = "Keep me";
    edited();
    const auto oldCount = engine.transport().numTracks.load();
    int row = 0;
    for (auto* child : grid.getChildren())
        if (auto* header = dynamic_cast<TrackHeader*> (child); header && row++ == 1)
        {
            auto menu = header->trackMenu();
            for (juce::PopupMenu::MenuItemIterator it (menu); it.next();)
                if (const auto& item = it.getItem(); item.text == "Delete track" && item.isEnabled && item.action)
                    item.action();
            break;
        }
    run (4);
    serviceHistory();
    if (engine.trackUsed (1) || engine.transport().numTracks.load() != oldCount || project.trackNames[2] != "Keep me")
        problems.add ("Delete track missed the clicked row");
    undoProject (false);
    run (4);
    if (! engine.trackUsed (1) || engine.transport().numTracks.load() != oldCount || project.trackNames[1] != "Remove me")
        problems.add ("Undo did not restore the deleted row");
    snapshotIssue = problems.joinIntoString ("; ");
}

juce::String MainComponent::checkKeysMinimum()
{
    juce::StringArray problems;
    const auto check = [&] (PaneLayout layout, const juce::String& name)
    {
        setPanes (layout);
        for (int pass = 0; pass < 2; ++pass)   // (the board strip comes and goes with the panes)
        {
            const auto smallest = minimumWindowSize();
            setSize (smallest.x, smallest.y);
        }
        keys.refreshNow();
        if (const auto text = keys.layoutProblem(); text.isNotEmpty())
            problems.add (name + " at " + juce::String (getWidth()) + " x " + juce::String (getHeight()) + ": " + text);
        if (keys.findParentComponentOfClass<juce::Viewport>() != nullptr)
            problems.add (name + ": Keys scrolls");
    };
    const auto with = [] (std::initializer_list<Pane> shown, PaneArrangement arrangement)
    {
        PaneLayout layout;
        layout.visible.fill (false);
        for (auto p : shown) layout.visible[(size_t) p] = true;
        layout.arrangement = arrangement;
        layout.setSplits (PaneLayout::kMaxSplit, PaneLayout::kMaxSplit);   // the dividers as far into Keys as they go
        return layout;
    };
    for (auto preset : { PanePreset::Default, PanePreset::Studio })
        check (PaneLayout (preset), panePresetName (preset));
    for (auto arrangement : { PaneArrangement::Columns, PaneArrangement::Row, PaneArrangement::Stack })
    {
        const juce::String name (paneArrangementName (arrangement));
        check (with ({ Pane::Looper, Pane::Song, Pane::Edit, Pane::Pedalboard, Pane::Keys }, arrangement), name + ", every pane");
        check (with ({ Pane::Looper, Pane::Song, Pane::Pedalboard, Pane::Keys }, arrangement), name + ", without Track");
        check (with ({ Pane::Pedalboard, Pane::Keys }, arrangement), name + ", tools");
        check (with ({ Pane::Song, Pane::Keys }, arrangement), name + ", Multitrack and Keys");
    }
    auto focus = with ({ Pane::Looper, Pane::Keys }, PaneArrangement::Columns);
    focus.setFocus (Pane::Keys);
    check (focus, "Focus");
    check (with ({ Pane::Keys }, PaneArrangement::Columns), "Keys alone");
    keys.startMapLearn();
    check (with ({ Pane::Keys }, PaneArrangement::Columns), "Learn this keyboard");
    engine.keyboardHub().cancelMapLearn();
    keys.refreshNow();

    // two wide windows (the second keeps the tools in a column): the divider still stops
    for (const auto width : { 2048, 3200 })
    {
        setPanes (with ({ Pane::Looper, Pane::Song, Pane::Pedalboard, Pane::Keys }, PaneArrangement::Columns));
        setSize (width, 1094);
        keys.refreshNow();
        if (const auto text = keys.layoutProblem(); text.isNotEmpty())
            problems.add (juce::String (width) + " x 1094: " + text);
    }
    check (with ({ Pane::Looper, Pane::Keys }, PaneArrangement::Columns), "Loops and Keys");
    return problems.joinIntoString ("; ");
}

juce::Image MainComponent::snapshotPanel (const juce::String& requested)
{
    // keys-oxygen / keys-minilab: the Keys view with that controller attached and a few
    // knobs / faders moved on the hardware (some away from the sound's value, so the pickup ticks show).
    // keys-<keyboard>-minimum: every arrangement of the panes in its smallest window, dividers pushed against Keys;
    // the picture is the last one (Keys and Loops). Keys must fit in each and nothing may scroll.
    const bool keysMinimum = requested.startsWith ("keys-") && requested.endsWith ("-minimum");
    const bool keysDemo = keysMinimum || requested == "keys-oxygen" || requested == "keys-oxygen-learn" || requested == "keys-oxygen-vocoder" || requested == "keys-minilab" || requested == "keys-keystep37" || requested == "keys-keystep";
    const auto which = keysDemo ? juce::String ("panes-keys") : requested;
    if (which == "perform-clicks")
    {
        setVisible (true); // JUCE hit testing requires a visible root even offscreen.
        Command reset;
        reset.type = Command::Type::ResetAll;
        engine.post (reset);
        reset.type = Command::Type::SetGridSize;
        reset.track = 1;
        reset.scene = kDefaultSceneCount;
        engine.post (reset);
        engine.setBoardMode (BoardMode::Loop);
        engine.setBoardSwitches ({ false, 0, 0 });
        PaneLayout layout;
        layout.applyPreset (PanePreset::Perform);
        setPanes (layout);
        const auto tick = [this]
        {
            engine.process (nullptr, 0, nullptr, 0, 128);
            timerCallback();
        };
        tick();
        tick();
        juce::StringArray errors;
        // Hit the actual audio-track FX button without opening a desktop window.
        const auto editTrack = grid.onEditTrackFx;
        int fxTrack = -1;
        grid.onEditTrackFx = [&] (int t) { fxTrack = t; };
        for (auto* header : grid.getChildren())
            if (dynamic_cast<TrackHeader*> (header) != nullptr)
                for (auto* control : header->getChildren())
                    if (auto* b = dynamic_cast<juce::Button*> (control); b && b->getTitle() == "Track FX 1"
                        && getComponentAt (getLocalPoint (b, b->getLocalBounds().getCentre())) == b && b->onClick)
                        b->onClick();
        grid.onEditTrackFx = editTrack;
        if (fxTrack != 0 || gridViewport.getWidth() < looperPane.getWidth() - 20)
            errors.add ("Track FX unreachable or the grid still reserves an inspector");
        bool mixerRequested = false;
        const auto openMixer = transportBar.onMixer;
        transportBar.onMixer = [&] { mixerRequested = true; };
        for (auto* child : transportBar.getChildren())
            if (auto* button = dynamic_cast<juce::TextButton*> (child); button && button->getButtonText() == "Mixer")
                if (getComponentAt (getLocalPoint (button, button->getLocalBounds().getCentre())) == button && button->onClick)
                    button->onClick();
        transportBar.onMixer = openMixer;
        if (! mixerRequested)
            errors.add ("Mixer button unreachable");
        // Hit-test from the window, so overlays and the wrong footer fail this check.
        const auto click = [&] (BoardSlot slot, bool drag = false)
        {
            const auto point = getLocalPoint (&boardStrip, boardStrip.switchBounds (slot).getCentre());
            auto* target = getComponentAt (point);
            if (target != &boardStrip)
            {
                errors.add (juce::String (boardSlotInfo (slot).label) + " unreachable");
                return;
            }
            const auto start = target->getLocalPoint (this, point).toFloat();
            const auto now = juce::Time::getCurrentTime();
            const auto event = [&] (bool down)
            {
                return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(),
                    ! down && drag ? juce::Point<float> (-10, -10) : start,
                    juce::ModifierKeys (juce::ModifierKeys::leftButtonModifier),
                    0, 0, 0, 0, 0, target, target, now, start, now, 1, ! down && drag);
            };
            target->mouseMove (event (true));
            const auto hand = target->getMouseCursor() == juce::MouseCursor::PointingHandCursor;
            if (hand == boardSlotInfo (slot).continuous)
                errors.add (juce::String (boardSlotInfo (slot).label) + " incorrect hover cursor");
            if (boardSlotInfo (slot).continuous)
                return;
            target->mouseDown (event (true));
            tick();
            target->mouseUp (event (false));
            tick();
            tick();
        };
        const auto route = boardStrip.onBoardSlot;
        for (int i = 0; i < kNumBoardSlots; ++i)
        {
            const auto slot = (BoardSlot) i;
            if (boardSlotInfo (slot).continuous)
            {
                click (slot);
                continue;
            }
            juce::String edges;
            boardStrip.onBoardSlot = [&] (BoardSlot hit, bool down)
            {
                edges += hit != slot ? "wrong" : down ? "down" : "up";
            };
            click (slot);
            click (slot, true);
            if (edges != "downupdownup")
                errors.add (juce::String (boardSlotInfo (slot).label) + " mouse edges: " + edges);
        }
        boardStrip.onBoardSlot = route;
        mixerEdited = false;
        markSessionSaved();
        serviceHistory();
        const auto initialVolume = engine.getMasterVolume();
        engine.setMasterVolume (0.35f);
        edited();
        const auto shortcut = [&] (int code)
        {
            keyPressed (juce::KeyPress (code, juce::ModifierKeys::commandModifier, 0));
            tick();
            tick();
            serviceHistory();
        };
        shortcut ('Z');
        if (engine.getMasterVolume() != initialVolume || updateSession().unsaved)
            errors.add ("Undo did not return to the clean mixer state");
        shortcut ('Y');
        if (std::abs (engine.getMasterVolume() - 0.35f) > 0.001f || ! updateSession().unsaved)
            errors.add ("Redo did not restore the mixer edit");
        shortcut ('Z');
        bool proceeded = false;
        if (! updateSession().unsaved)
            confirmLeave ([&proceeded] { proceeded = true; });
        if (! proceeded)
            errors.add ("Blank project requested a save");
        // The save callback runs after another edit, so only the state actually written is clean.
        const auto scratch = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                 .getChildFile ("LoopMindSaveTest-" + juce::Uuid().toString());
        project.folder = scratch;
        shortcut ('Y');
        saveProject (false);
        engine.setMasterVolume (0.6f);
        edited();
        if (writer) writer->waitForThreadToExit (-1);
        serviceAutosave();
        if (! scratch.getChildFile (ProjectIO::kProjectFileName).existsAsFile() || ! updateSession().unsaved)
            errors.add ("Saving a snapshot cleared a later edit");
        shortcut ('Z');
        if (updateSession().unsaved || std::abs (engine.getMasterVolume() - 0.35f) > 0.001f)
            errors.add ("Undo missed the state saved in the background");
        shortcut ('Z');
        if (! updateSession().unsaved)
            errors.add ("Undo past the save would discard changes on quit");
        scratch.getChildFile (ProjectIO::kProjectFileName).deleteFile();
        scratch.deleteFile();
        project.folder = juce::File();
        mixerEdited = false;
        markSessionSaved();
        click (BoardSlot::Function1);
        if (! updateSession().unsaved)
            errors.add ("Adding a track did not require a save");
        project.folder = juce::File::getSpecialLocation (juce::File::tempDirectory);
        mixerEdited = false;
        markSessionSaved();
        proceeded = false;
        if (! updateSession().unsaved)
            confirmLeave ([&proceeded] { proceeded = true; });
        if (! proceeded)
            errors.add ("Unchanged saved project requested a save");
        // a save that waits for a MIDI edit: the project is not left before it is over
        bool waited = false;
        proceeded = false;
        editsWait = [&waited] (bool) { waited = true; };
        confirmLeave ([&proceeded] { proceeded = true; });
        if (proceeded || waited)
            errors.add ("A project was left while a save waited for a MIDI edit");
        endEditsWait (true);
        if (! proceeded || ! waited || editsWait || queuedAction)
            errors.add ("Leaving did not go on after a save that waited for a MIDI edit");
        edited();
        if (! updateSession().unsaved)
            errors.add ("Mixer edit did not require a save");
        project.folder = juce::File();
        if (engine.transport().numTracks.load() != 2)
            errors.add ("FUNCTION 1 did not add exactly one track");
        click (BoardSlot::A);
        const auto state = engine.slotStatus (0, 0).getState();
        if (state != ClipState::Recording && state != ClipState::ArmedRecord)
            errors.add ("A did not start recording");
        std::array<juce::Rectangle<int>, kNumBoardSlots> before {};
        for (int i = 0; i < kNumBoardSlots; ++i)
            before[(size_t) i] = getLocalArea (&boardStrip, boardStrip.switchBounds ((BoardSlot) i));
        click (BoardSlot::Function2);
        for (int i = 0; i < kNumBoardSlots; ++i)
        {
            const auto slot = (BoardSlot) i;
            if (PedalboardLayout::cellOf (slot)[0] >= 0
                && before[(size_t) i] != getLocalArea (&performPedals, performPedals.switchBounds (slot)))
                errors.add (juce::String (boardSlotInfo (slot).label) + " moved or resized when changing modes");
        }
        if (engine.fbv().mode() != BoardMode::Pedalboard || ! performPedals.isVisible() || boardStrip.isVisible())
            errors.add ("FUNCTION 2 did not switch to Pedals");
        // Exercise the tile bodies, outside their assignment badges, knobs and selectors.
        performPedals.refresh();
        const auto pedalRoute = performPedals.onBoardSlot;
        for (int i = 0; i < kNumBoardSlots; ++i)
        {
            const auto slot = (BoardSlot) i;
            if (boardSlotInfo (slot).continuous || slot == BoardSlot::Function2) continue;
            const auto bounds = performPedals.switchBounds (slot);
            const auto point = getLocalPoint (&performPedals, juce::Point<int> (bounds.getX() + 2, bounds.getY() + 3));
            auto* target = getComponentAt (point);
            if (! target) { errors.add ("Pedal tile unreachable"); continue; }
            juce::String edges;
            performPedals.onBoardSlot = [&] (BoardSlot hit, bool down)
            {
                edges += hit != slot ? "wrong" : down ? "down" : "up";
            };
            const auto p = target->getLocalPoint (this, point).toFloat();
            const auto now = juce::Time::getCurrentTime();
            const juce::MouseEvent event (juce::Desktop::getInstance().getMainMouseSource(), p,
                juce::ModifierKeys (juce::ModifierKeys::leftButtonModifier), 0, 0, 0, 0, 0, target, target, now, p, now, 1, false);
            target->mouseDown (event);
            target->mouseUp (event);
            if (edges != "downup")
                errors.add (juce::String (boardSlotInfo (slot).label) + " Pedalboard mouse edges: " + edges);
        }
        performPedals.onBoardSlot = pedalRoute;
        setBoardMode (BoardMode::Loop);
        tick();
        click (BoardSlot::Function1);
        if (engine.transport().numTracks.load() != 3)
            errors.add ("Looper controls did not resume after returning from Pedals");
        snapshotIssue = errors.joinIntoString ("; ");
        return createComponentSnapshot (getLocalBounds(), true, snapshotScale);
    }
    if (which == "add-track-routes")
    {
        // Every "+ Track" route as the app wires it, pressed for real: the Loops pane's button,
        // FUNCTION 1 and an empty track switch (D) of the board. Each must select the new track,
        // turn its MON on and carry the live audio track's chain, preset and user plugins over
        // (BoardController). Anything else is a snapshot problem: --snapshot exits with 1.
        checkAddTrackRoutes();
        PaneLayout layout;
        layout.showOnly (Pane::Looper);
        setPanes (layout);
        timerCallback();
        resized();
        return createComponentSnapshot (getLocalBounds(), true, snapshotScale);
    }
    if (which.startsWith ("tracks-demo"))
    {
        // tracks-demo[-few][-noboard][-bottom]: the Loops pane with every track, a long track name and the
        // click track (-few: the tracks a new project has; -noboard: the board strip closed; -bottom:
        // scrolled to the last rows)
        const bool few = which.contains ("-few");
        if (! few)
        {
            Command size;
            size.type = Command::Type::SetGridSize;
            size.track = kMaxTracks;
            size.scene = kDefaultSceneCount;
            engine.post (size);
            project.trackNames[0] = "Acoustic guitar, close microphone and room";
        }
        else
        {
            Command clear;
            clear.type = Command::Type::ResetAll;
            engine.post (clear);
            ProjectIO::resetMixer (engine);
            project = ProjectInfo();
            ProjectIO::installTrackChains (engine, project);
            ProjectIO::installDefaultTracks (engine, project);
            boardController.projectChanged();
            engine.process (nullptr, 0, nullptr, 0, 128);
        }
        if (! which.contains ("-noclick"))
            engine.addClickTrack();
        engine.process (nullptr, 0, nullptr, 0, 128);
        PaneLayout layout;
        layout.showOnly (Pane::Looper);
        setPanes (layout);
        if (which.contains ("-noboard"))
            settings.footerBoard = FooterBoard::Hidden;
        timerCallback();
        resized();
        layoutGrid();
        if (which.contains ("-bottom"))
            gridViewport.setViewPosition (0, grid.getHeight());
        return createComponentSnapshot (getLocalBounds(), true, snapshotScale);
    }
    if (which.startsWith ("multitrack-demo"))
    {
        // multitrack-demo[-empty|-many][-noclick|-click|-stems|-return]: the Multitrack with the click on
        // (-noclick: off, no click track; -click presses the switch in the click's row, -stems saves with
        // Stems on, -return presses Stop and go to the beginning)
        while (song.numTracks() > 0)
            song.removeTrack (0);
        if (which.contains ("-noclick"))
            engine.removeClickTrack();
        else
            engine.addClickTrack();
        engine.setAppMode (AppMode::Song);
        auto take = std::make_shared<SongTake>();
        take->channels.resize (1);
        for (int i = 0; i < 192000; ++i)
            take->channels[0].push_back (0.5f * std::sin ((float) i * 0.02f) * (float) (i % 24000) / 24000.0f);
        const auto add = [&] (int lane, int64_t start)
        {
            SongItem item;
            item.track = lane;
            item.start = start;
            item.take = take;
            item.length = take->length();
            song.insert (item);
        };
        if (! which.contains ("-empty"))
        {
            song.addTrack ("Acoustic guitar, close microphone and room");
            song.addInstrumentTrack (InstrumentPresets::defaultIndex());
            add (0, 0);
            add (1, 96000);
            if (which.contains ("-many"))
                while (song.numTracks() < 8)
                    add (song.addTrack(), 48000);
        }
        engine.process (nullptr, 0, nullptr, 0, 128);
        PaneLayout layout;
        layout.showOnly (Pane::Song);
        setPanes (layout);
        timerCallback();
        resized();
        songView.refreshNow();
        if (which.contains ("-return"))
            snapshotIssue = checkSongReturn();
        if (which.contains ("-click"))
            snapshotIssue = checkSongClick();
        if (which.contains ("-stems"))
            snapshotIssue = checkSongStems();
        return createComponentSnapshot (getLocalBounds(), true, snapshotScale);
    }
    if (which == "first-loop")
    {
        Command clear;
        clear.type = Command::Type::ResetAll;
        engine.post (clear);
        ProjectIO::resetMixer (engine);
        project = ProjectInfo();
        song.projectLoaded();
        ProjectIO::installTrackChains (engine, project);   // every track: the whole chain, all off
        ProjectIO::installDefaultTracks (engine, project);
        boardController.projectChanged();
        boardController.loadStartupSound (true, 0);
        engine.process (nullptr, 0, nullptr, 0, 128);
        timerCallback();
        return createComponentSnapshot (getLocalBounds(), true, snapshotScale);
    }
    if (which == "pedalboard" || which == "pedalboard-looper" || which == "pedalboard-tall" || which == "pedalboard-split")
    {
        ProjectIO::installTrackChains (engine, project);
        boardController.projectChanged();
        boardController.loadStartupSound (true);
        if (which == "pedalboard-tall")
        {
            setSize (900, 1080);
            Command reset;
            reset.type = Command::Type::ResetAll;
            engine.post (reset);
            boardController.recallPresetAt (0);
        }
        engine.setBoardMode (which == "pedalboard-looper" ? BoardMode::Loop : BoardMode::Pedalboard);
        showModeView();
        PaneLayout layout;
        if (which == "pedalboard-split")
            layout.toggle (Pane::Pedalboard);  // default half-width column beside Loops
        else
            layout.showOnly (Pane::Pedalboard);
        setPanes (layout);
        engine.process (nullptr, 0, nullptr, 0, 128);
        timerCallback();
        pedalboard.refresh();   // the snapshot precedes the board's first timer tick
        resized();
        if (! pedalboard.controlsFit()) snapshotIssue = "Pedalboard controls do not fit";
        if (which == "pedalboard-split")
        {
            auto pedals = pedalboard.switchBounds (BoardSlot::BankDown).getUnion (pedalboard.switchBounds (BoardSlot::Stomp));
            return pedalboard.createComponentSnapshot (pedals.expanded (2), true, 2.0f);
        }
        if (which == "pedalboard-tall")
            return pedalboard.createComponentSnapshot (pedalboard.getLocalBounds(), true, snapshotScale);
        return createComponentSnapshot (getLocalBounds(), true, snapshotScale);
    }
    if (which == "split-demo")
    {
        // a synthetic song item split into stems by the real model (LOOPMIND_STEM_MODEL or the
        // installed copy), its stack expanded: the SONG view after Split stems
        PaneLayout layout;
        layout.showOnly (Pane::Song);
        setPanes (layout);
        ProjectIO::installTrackChains (engine, project);
        const double rate = 48000.0;
        auto take = std::make_shared<SongTake>();
        const int n = (int) (rate * 12.0);
        take->channels.assign (2, std::vector<float> ((size_t) n));
        unsigned seed = 7;
        for (int i = 0; i < n; ++i)
        {
            const auto t = (float) i / (float) rate;
            const auto beat = std::fmod (t, 0.5f);
            seed = seed * 1664525u + 1013904223u;
            const auto hat = ((float) (seed >> 9) / 8388608.0f - 1.0f) * std::exp (-beat * 60.0f) * 0.2f;
            const auto kick = std::sin (6.2831853f * 55.0f * beat) * std::exp (-beat * 12.0f) * 0.5f;
            const auto bass = 0.25f * std::sin (6.2831853f * (t < 6.0f ? 41.2f : 49.0f) * t);
            const auto lead = 0.12f * std::sin (6.2831853f * 440.0f * t + 3.0f * std::sin (6.2831853f * 5.0f * t));
            take->channels[0][(size_t) i] = hat + kick + bass + lead;
            take->channels[1][(size_t) i] = hat * 0.7f + kick + bass + lead * 0.6f;
        }
        SongItem item;
        item.track = 0;
        item.start = song.barSamples();
        item.length = n;
        item.name = "Demo song";
        item.take = take;
        const auto sourceId = song.insert (item);
       #if LOOPMIND_STEMS
        std::vector<std::function<void()>> posted;
        std::mutex postLock;
        StemResult result;
        bool done = false;
        StemJob job (take, rate, makeDemucsSeparator (StemModelFile::path()), [] (float, const juce::String&) {},
                     [&] (StemResult r) { result = std::move (r); done = true; },
                     [] (const juce::String& e) { DBG (e); });
        job.setPoster ([&] (std::function<void()> f) { const std::lock_guard<std::mutex> g (postLock); posted.push_back (std::move (f)); });
        job.start();
        while (job.isRunning())
            juce::Thread::sleep (50);
        for (auto& f : posted)
            f();
        if (done)
        {
            const auto ids = song.addStems (sourceId, result.takes);
            if (const auto* s = song.find (sourceId))
                songView.setStackExpanded (s->stack, true);
            songView.setSelection (ids);
        }
       #endif
        engine.process (nullptr, 0, nullptr, 0, 128);
        timerCallback();
        resized();
        return createComponentSnapshot (getLocalBounds(), true, snapshotScale);
    }
    if (which == "song-mode" || which == "loop-mode" || which == "song-mode-both")
    {
        // song-mode: the SONG pane with three SONG tracks (a recorded-looking take, a printed
        // loop, an empty selected one), Song mode. loop-mode: LOOPER + SONG, Loop mode. song-mode-both: LOOPER + SONG, Song mode (the pane edge).
        const bool songMode = which != "loop-mode";
        ProjectIO::installTrackChains (engine, project);
        boardController.projectChanged();
        boardController.loadStartupSound (true);
        while (song.numTracks() > 0)
            song.removeTrack (0);
        song.addTrack ("Vocal take");
        song.addTrack ("Loop print with a long name");
        song.addTrack ("Bass");
        const double rate = 48000.0;
        const int n = (int) (rate * 6.0);
        auto take = std::make_shared<SongTake>();
        take->channels.assign (1, std::vector<float> ((size_t) n));
        for (int i = 0; i < n; ++i)
        {
            const auto t = (float) i / (float) rate;
            take->channels[0][(size_t) i] = 0.4f * std::sin (6.2831853f * 220.0f * t) * (0.4f + 0.6f * std::sin (3.1f * t) * std::sin (3.1f * t));
        }
        SongItem a;
        a.track = 0;
        a.start = song.barSamples();
        a.length = n;
        a.name = "Take 1";
        a.take = take;
        song.insert (a);
        SongItem b = a;
        b.track = 1;
        b.start = song.barSamples() * 3;
        b.sourceTrack = 0;
        b.printed = true;
        b.name = "Fingerpicked guitar";
        song.insert (b);
        song.selectTrack (2);
        PaneLayout layout;
        layout.visible.fill (false);
        layout.visible[(size_t) Pane::Song] = true;
        if (which != "song-mode")
            layout.visible[(size_t) Pane::Looper] = true;
        setPanes (layout);
        setAppMode (songMode, false);
        engine.process (nullptr, 0, nullptr, 0, 128);
        timerCallback();
        resized();
        return createComponentSnapshot (getLocalBounds(), true, snapshotScale);
    }
    if (which == "loop-stack" || which == "loop-stack-two")
    {
        // six tracks with long names; scene 1 (six loops, one muted) collapsed into one stack on track 1, and
        // scene 2 (two loops) copied as a stack to track 2, scene 4. loop-stack opens the six, loop-stack-two the two.
        constexpr int tracks = 6;
        Command grid6;
        grid6.type = Command::Type::ResetAll;
        engine.post (grid6);
        grid6.type = Command::Type::SetGridSize;
        grid6.track = tracks;
        grid6.scene = kDefaultSceneCount;
        engine.post (grid6);
        ProjectIO::resetMixer (engine);
        project = ProjectInfo();
        song.projectLoaded();
        engine.process (nullptr, 0, nullptr, 0, 128);
        const char* names[] = { "Fingerpicked guitar", "Electric bass and octave doubles", "Hand percussion",
                                "Room and harmonics", "Synth pad with a very long name", "Vocal" };
        for (int t = 0; t < tracks; ++t)
            project.trackNames[(size_t) t] = names[t];
        ProjectIO::installTrackChains (engine, project);
        std::vector<float> sample (72000);
        const float* channels[] { sample.data() };
        for (int t = 0; t < tracks; ++t)
            for (int sc = 0; sc < 2; ++sc)
            {
                if (sc == 1 && t > 1)
                    continue;
                const double base = 82.4 * (1.0 + 0.3 * t + 0.2 * sc);
                const auto len = (size_t) (t == 2 ? 36000 : 72000);   // the percussion repeats twice
                for (size_t i = 0; i < len; ++i)
                {
                    const auto time = (double) i / 48000.0;
                    sample[i] = (float) (0.6 * std::exp (-4.0 * std::fmod (time, 0.12 + 0.09 * t)) * std::sin (juce::MathConstants<double>::twoPi * time * base));
                }
                engine.installClip (t, sc, channels, 1, (int64_t) len);
            }
        engine.trackParams (3).mute.store (true);
        engine.trackParams (1).volume.store (0.7f);
        engine.process (nullptr, 0, nullptr, 0, 128);
        juce::String error;
        LoopStacks::dropScene (engine, project, 0, 0, 0, error);
        LoopStacks::dropScene (engine, project, 1, 1, 3, error);
        for (int i = 0; i < 4; ++i)
            engine.process (nullptr, 0, nullptr, 0, 128);
        engine.postAction (Action::LaunchScene);
        for (int i = 0; i < 60; ++i)
            engine.process (nullptr, 0, nullptr, 0, 128);
        PaneLayout layout;
        layout.visible.fill (false);
        layout.visible[(size_t) Pane::Looper] = true;
        setPanes (layout);
        timerCallback();
        const auto openTrack = which == "loop-stack" ? 0 : 1, openScene = which == "loop-stack" ? 0 : 3;
        grid.setStackExpanded (openTrack, openScene, true);
        timerCallback();
        resized();
        // the open stack's members' drawer is on screen: inside the grid's visible area
        const auto open = grid.stackDrawerArea (openTrack, openScene);
        const auto visible = gridViewport.getViewArea();
        if (open.isEmpty() || ! visible.contains (open))
            snapshotIssue = "loop stack drawer " + open.toString() + " is outside the visible grid " + visible.toString();
        return createComponentSnapshot (getLocalBounds(), true, snapshotScale);
    }
    if (which == "song-capture")
    {
        // a take running with two LOOPER loops launched during it: their boxes grow on the scene's lane
        ProjectIO::installTrackChains (engine, project);
        while (song.numTracks() > 0)
            song.removeTrack (0);
        song.addTrack ("Guitar");
        song.addTrack ("Verse");
        project.songTracks[1].captureScene = 0;
        song.selectTrack (0);
        const int64_t loop = 96000;
        std::vector<float> data ((size_t) loop, 0.1f);
        const float* ptrs[] { data.data() };
        engine.installClip (0, 0, ptrs, 1, loop);
        engine.installClip (1, 0, ptrs, 1, loop / 2);
        engine.service();
        const auto post = [this] (Command::Type type, int track, int scene, int64_t i64 = 0, double value = 0.0)
        {
            Command c;
            c.type = type;
            c.track = track;
            c.scene = scene;
            c.i64 = i64;
            c.value = value;
            engine.post (c);
        };
        post (Command::Type::SetMode, 0, 0, (int) LoopMode::Free);
        post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
        engine.process (nullptr, 0, nullptr, 0, 128);
        engine.song().locate (song.barSamples());
        engine.process (nullptr, 0, nullptr, 0, 128);
        engine.startSongRecord (0);
        const auto run = [this] (int samples)
        {
            for (int done = 0; done < samples; done += 512)
            {
                engine.process (nullptr, 0, nullptr, 0, 512);
                engine.service();
            }
        };
        run (48000);
        post (Command::Type::Launch, 0, 0);
        run (48000);
        post (Command::Type::Launch, 1, 0);
        run (96000);
        post (Command::Type::StopTrack, 1, 0);
        run (24000);
        PaneLayout layout;
        layout.visible.fill (false);
        layout.visible[(size_t) Pane::Song] = true;
        setPanes (layout);
        setAppMode (true, false);
        timerCallback();
        resized();
        return createComponentSnapshot (getLocalBounds(), true, snapshotScale);
    }
    const bool layoutDemo = which.startsWith ("layout-");
    if (layoutDemo || which.startsWith ("panes") || which == "song-demo" || which == "stem-demo" || which == "stem-edit")
    {
        // --panel panes-looper-pedalboard-keys[-row|-stack][-fullfooter|-compactfooter][-message][-preset]: the views on
        // screen together (the footer board as chosen, a status message up); track 4
        // plays an instrument (selected) so Keys shows its picker; -preset: it plays preset 3 (the board marks DELAY)
        PaneLayout layout;
        layout.visible.fill (false);
        for (const auto& token : juce::StringArray::fromTokens (which == "song-demo" ? juce::String ("-looper-song-row")
                                                                                          : which == "stem-demo" ? juce::String ("-song-edit-stack")
                                                                                          : which == "stem-edit" ? juce::String ("-edit")
                                                                                          : layoutDemo ? which
                                                                                          : which.fromFirstOccurrenceOf ("panes", false, false), "-", ""))
        {
            for (int p = 0; p < kPaneCount; ++p)
                if (token.equalsIgnoreCase (paneId ((Pane) p)) || token.equalsIgnoreCase (paneName ((Pane) p)))
                    layout.visible[(size_t) p] = true;
            if (token == "row") layout.arrangement = PaneArrangement::Row;
            if (token == "stack") layout.arrangement = PaneArrangement::Stack;
            if (token == "fullfooter") settings.footerBoard = FooterBoard::Full;
            if (token == "compactfooter") settings.footerBoard = FooterBoard::Hidden;
            if (token == "message") showError ("Show another view before hiding Loops");
            if (token == "tempo")   // Tempo mode with a one-bar count-in
            {
                Command c;
                c.type = Command::Type::SetMode;
                c.i64 = (int) LoopMode::Tempo;
                engine.post (c);
                c.type = Command::Type::SetCountIn;
                c.i64 = 1;
                engine.post (c);
            }
        }
        if (layoutDemo)
        {
            const auto preset = (which.contains ("tiles") || which.contains ("default")) ? PanePreset::Default
                                : which.contains ("perform") ? PanePreset::Perform
                                : which.contains ("studio") ? PanePreset::Studio : PanePreset::Arrange;
            layout.applyPreset (preset);
            if (which.contains ("pedalboard"))
                engine.setBoardMode (BoardMode::Pedalboard);
        }
        else if (layout.visibleCount() == 0)
            layout.showOnly (Pane::Looper);
        else
            layout.centreAll();
        ProjectIO::installTrackChains (engine, project);
        boardController.projectChanged();
        boardController.loadStartupSound (true);
        InstrumentTracks::chooseSlot (engine, project, 3, InstrumentPresets::indexOf ("ep-tine"));
        project.trackNames[3] = "Keys";
        Command select;
        select.type = Command::Type::Select;
        select.track = 3;
        select.scene = 0;
        engine.post (select);
        for (int i = 0; i < 4; ++i)
            engine.process (nullptr, 0, nullptr, 0, 128);
        if (juce::StringArray::fromTokens (which, "-", "").contains ("preset"))
        {
            // -preset: the live track plays preset 3 (Lead), so the board marks DELAY's hold
            boardController.update();
            const auto said = std::exchange (boardController.onStatus, nullptr);   // no toast over the picture
            boardController.recallPresetAt (2);
            boardController.onStatus = said;
        }
        setPanes (layout);
        const bool focusEditor = which.contains ("focus-editor");
        const bool recorded = which.contains ("takes");
        const bool multiTake = layoutDemo && (which.contains ("armed") || which.contains ("recording") || recorded);
        if (multiTake)
        {
            while (song.numTracks() > 0)
                song.removeTrack (0);
            song.addTrack ("Guitar");
            song.addTrack ("Room mic");
            song.addTrack ("Keys");
            song.addTrack ("Bass and octave doubles");
            song.addClip (0, 0, 0, 0, song.barSamples());
            song.addClip (3, 1, 2, 0, song.barSamples());
            song.addClip (1, 0, 3, 0, 4 * song.barSamples());
            songView.locate (song.barSamples());
        }
        else if (layout.isVisible (Pane::Song) || layout.isVisible (Pane::Edit) || focusEditor || which.contains ("focus-song"))
        {
            const auto faded = fillSnapshotSong();
            if (layout.isVisible (Pane::Edit) || focusEditor)
            {
                // the faded Keys item, with a gain below 0 dB, in the editor
                if (const auto* it = song.find (faded))
                {
                    auto copy = *it;
                    copy.gain = 0.72f;
                    const auto n = it->length;   // trimmed both ends: the take beyond shows greyed
                    copy.start += n / 8;
                    copy.offset = n / 8;
                    copy.length = n * 3 / 4;
                    song.update (copy);
                    songView.setSelection ({ faded });
                    stemEditor.showItem (faded);
                    stemEditor.locate (it->start + it->length * 2 / 5);
                }
            }
        }
        if (which.contains ("loopregion"))
            songView.setLoopRange (song.barSamples(), 3 * song.barSamples(), true);
        if (keysDemo)
        {
            const bool keyStep37 = requested.startsWith ("keys-keystep37"), keyStep = ! keyStep37 && requested.startsWith ("keys-keystep");
            const auto name = requested.startsWith ("keys-oxygen") ? juce::String ("Oxygen 49 MKV")
                            : keyStep37 ? juce::String ("KeyStep 37") : keyStep ? juce::String ("KeyStep") : juce::String ("MiniLab37 MIDI");
            const auto key = MidiDuplicateFilter::deviceOf (name);
            const auto id = midiDeviceId (key);
            engine.keyboardHub().attachDevice (id, KeyboardLayouts::forDeviceName (name));
            keys.keyboards = [id, key] { return std::vector<std::pair<uint32_t, juce::String>> { { id, key } }; };
            const bool oxygen = requested.startsWith ("keys-oxygen");
            const int knobCCs[] = { oxygen ? 31 : 74, oxygen ? 33 : 71, oxygen ? 34 : 76, oxygen ? 56 : 77 };
            if (keyStep)
            {
                // the Rec button struck (MMC), a pitch bend and a mod strip touch
                const uint8_t rec[6] { 0xf0, 0x7f, 0x7f, 0x06, 0x06, 0xf7 }, bend[3] { 0xe0, 0, 80 }, mod[3] { 0xb0, 1, 70 };
                engine.pushKeyboardMidi (id, rec, 6, 1);
                engine.pushKeyboardMidi (id, bend, 3, 1);
                engine.pushKeyboardMidi (id, mod, 3, 1);
            }
            if (keyStep37)
            {
                // bank A knobs 1-2, bank B knob 1 and bank C knob 4 turned; a bend strip touch
                const int ccs[] = { 16, 17, 74, 72 }, values[] = { 100, 30, 64, 127 };
                for (int i = 0; i < 4; ++i)
                {
                    const uint8_t m[3] { 0xb0, (uint8_t) ccs[i], (uint8_t) values[i] };
                    engine.pushKeyboardMidi (id, m, 3, 1);
                }
                const uint8_t bend[3] { 0xe0, 0, 90 };
                engine.pushKeyboardMidi (id, bend, 3, 1);
            }
            const int knobValues[] = { 100, 30, 64, 127 };
            const int faderCCs[] = { oxygen ? 20 : 82, oxygen ? 21 : 83, oxygen ? 22 : 85 };
            const int faderValues[] = { 20, 100, 64 };
            for (int i = 0; i < (oxygen || requested.startsWith ("keys-minilab") ? 4 : 0); ++i)
            {
                const uint8_t m[3] { 0xb0, (uint8_t) knobCCs[i], (uint8_t) knobValues[i] };
                engine.pushKeyboardMidi (id, m, 3, 1);
            }
            for (int i = 0; i < (oxygen || requested.startsWith ("keys-minilab") ? 3 : 0); ++i)
            {
                const uint8_t m[3] { 0xb0, (uint8_t) faderCCs[i], (uint8_t) faderValues[i] };
                engine.pushKeyboardMidi (id, m, 3, 1);
            }
            // the pads are on, with a pads track, and a hardware bank B pad was hit
            engine.keyboardHub().setPadsActive (true);
            for (int t = 0; t < engine.transport().numTracks.load(); ++t)
                if (engine.getTrackInstrument (t) == nullptr)
                {
                    InstrumentTracks::chooseSlot (engine, project, t, InstrumentPresets::defaultPadsIndex());
                    break;
                }
            if (requested.startsWith ("keys-oxygen-vocoder"))
                InstrumentTracks::chooseVocoder (engine, project, engine.transport().selectedTrack.load(), InstrumentTracks::vocoderChoices().back());
            engine.process (nullptr, 0, nullptr, 0, 128);
            const uint8_t padHit[3] { oxygen ? (uint8_t) 0x90 : (uint8_t) 0x99, 44, 100 };
            engine.pushKeyboardMidi (id, padHit, 3, 1);
            for (int i = 0; i < 4; ++i)
                engine.process (nullptr, 0, nullptr, 0, 128);
            if (requested == "keys-oxygen-learn")
            {
                // The map status as the keyboard is found (not recognised until a control only one known map
                // has moves: fader 1 of the Dec 5 preset), then "Learn this keyboard" one step in: the Dec 14
                // preset's F1 (CC 33) taken, fader 2 asked for. Each is checked (--snapshot exits with 1 otherwise).
                auto& hub = engine.keyboardHub();
                const auto profile = hub.profileOf (id);
                juce::StringArray problems;
                const auto send = [this, id] (int cc, int value)
                {
                    const uint8_t m[3] { 0xb0, (uint8_t) cc, (uint8_t) value };
                    engine.pushKeyboardMidi (id, m, 3, 1);
                    for (int i = 0; i < 4; ++i)
                        engine.process (nullptr, 0, nullptr, 0, 128);
                    keys.refreshNow();
                };
                hub.setPreset (-1, profile);
                keys.refreshNow();
                if (! keys.statusText().contains ("preset not recognised - press the button under fader 1"))
                    problems.add ("unknown preset: the Keys view says \"" + keys.statusText() + "\"");
                send (20, 50);   // fader 1 of the Dec 5 preset
                if (! keys.statusText().startsWith ("Oxygen 49: full map (Dec 5 preset)"))
                    problems.add ("fader 1 moved: the Keys view says \"" + keys.statusText() + "\"");
                keys.startMapLearn();
                keys.refreshNow();
                if (! keys.learnStepText().contains ("Move fader 1 (F1)"))
                    problems.add ("learn step 1: \"" + keys.learnStepText() + "\"");
                send (33, 64);   // the Dec 14 preset's fader 1
                if (! keys.learnStepText().contains ("Step 2 of") || ! keys.learnStepText().contains ("Move fader 2 (F2)"))
                    problems.add ("learn step 2: \"" + keys.learnStepText() + "\"");
                if (! keys.statusText().contains ("F1: CC 33"))
                    problems.add ("learn check: \"" + keys.statusText() + "\"");
                snapshotIssue = problems.joinIntoString ("; ");
            }
        }
        if (layoutDemo)
        {
            if (multiTake)
            {
                setAppMode (true, false);
                engine.setSongTrackInput (0, 0, false);
                engine.setSongTrackInput (1, 1, false);
                song.setInstrumentPreset (2, InstrumentPresets::indexOf ("ep-tine"));
                for (int t = 0; t < song.numTracks(); ++t)
                    if (song.isArmed (t) != (t < 3))
                        song.toggleArm (t);
                song.selectTrack (2);
                engine.setSongTrackMonitor (0, true);
                engine.setSongTrackMonitor (1, true);
                engine.process (nullptr, 0, nullptr, 0, 128);
                engine.song().locate (song.barSamples());
                engine.process (nullptr, 0, nullptr, 0, 128);
                if (which.contains ("recording") || recorded)
                {
                    songRecordToggle();
                    std::array<float, 512> a {}, b {};
                    const float* in[] { a.data(), b.data() };
                    for (int i = 0; i < 260; ++i)
                    {
                        const uint8_t key[3] { (uint8_t) (i % 32 == 0 ? 0x90 : 0x80), (uint8_t) (55 + i / 32), 96 };
                        if (i % 16 == 0) engine.pushKeyboardMidi (1, key, 3);
                        for (size_t j = 0; j < a.size(); ++j)
                        {
                            a[j] = 0.6f * std::sin ((float) j * 0.1f) * std::exp (-0.12f * (float) (i % 24));
                            b[j] = 0.4f * std::cos ((float) j * 0.2f) * std::exp (-0.09f * (float) (i % 40));
                        }
                        engine.process (in, 2, nullptr, 0, (int) a.size());
                        engine.service();
                    }
                    if (recorded)
                    {
                        songRecordToggle();
                        engine.process (in, 2, nullptr, 0, (int) a.size());
                        engine.service();
                        song.serviceRecording();
                    }
                }
                songView.refreshNow();
            }
            if (which.contains ("songtarget")) setAppMode (true, false);
            if (which.endsWith ("-board")) board.setVisible (true);
            if (which.contains ("focus"))
            {
                selectLayout (PanePreset::Focus);
                const auto view = which.contains ("focus-song") ? Pane::Song
                                : which.contains ("focus-pedalboard") ? Pane::Pedalboard
                                : which.contains ("focus-keys") ? Pane::Keys
                                : focusEditor ? Pane::Edit : Pane::Looper;
                togglePane (view);
                if (which.contains ("restore")) focusPane (Pane::Count);
            }
        }
        timerCallback();
        // Preview connected inputs and warning colours without opening a real device.
        const bool inputs = which.contains ("inputs");
        if (inputs || which.contains ("cpu-high") || which.contains ("cpu-overload"))
        {
            const bool overloaded = which.contains ("cpu-overload");
            const float peak = overloaded ? 1.1f : which.contains ("cpu-high") ? 0.85f : 0.45f;
            transportBar.refresh (0.42, peak, overloaded ? 1u : 0u, latencyShort(),
                                  inputs ? juce::String ("FBV: connected  |  Keys: 2/2") : midiRouter.getSummary(), inputs, 0.0f);
        }
        keys.refreshNow();
        resized();
        if (keysMinimum)
            snapshotIssue = checkKeysMinimum();
        else if (keysDemo && snapshotIssue.isEmpty())   // (the learn panel has its own)
            snapshotIssue = keys.layoutProblem();
        if ((which == "layout-default" || which == "panes-looper-song-pedalboard") && getWidth() >= 2048)
        {
            // Loops and Multitrack with tools, on a 1440p screen at 125% and wider: every scene and track of
            // Loops shows, and Keys fits
            if (gridViewport.canScrollHorizontally() || gridViewport.canScrollVertically())
                snapshotIssue = "Loops scrolls: " + grid.getBounds().toString() + " in " + gridViewport.getBounds().toString();
            else if (layout.isVisible (Pane::Keys))
                snapshotIssue = keys.layoutProblem();
        }
        if (layoutDemo && layout.isVisible (Pane::Pedalboard))
        {
            pedalboard.refresh();
            if (which == "layout-studio-pedalboard" && ! pedalboard.controlsFit())
                snapshotIssue = "A pedalboard control is hidden, clipped, overlapping or incorrectly labelled";
        }
        if (layoutDemo && which.startsWith ("layout-perform") && which.endsWith ("-rack"))
        {
            struct RackInsert final : FxInserts
            {
                void prepare (double, int) override {}
                void processPoint (int, float* const*, int, int) noexcept override {}
                int latencySamples() const noexcept override { return 0; }
                int slotState (int slot) const noexcept override { return slot == 0 ? 1 : slot == 1 ? 0 : -1; }
                juce::String slotName (int slot) const override
                {
                    return slot == 0 ? "Tape Echo" : slot == 1 ? "Long Stereo Echo and Modulation" : "";
                }
            };
            const bool pedals = which.contains ("pedalboard");
            auto& surface = pedals ? static_cast<juce::Component&> (performPedals) : static_cast<juce::Component&> (performRack);
            if (pedals)
            {
                performPedals.refresh();
                if (! performPedals.isVisible() || ! performPedals.controlsFit())
                    snapshotIssue = "Perform FX switch controls missing or clipped";
            }
            // Exercise a dial on the actual visible surface, including the FX switches.
            const auto findDial = [&] (auto&& self, juce::Component& parent) -> juce::Slider*
            {
                if (! parent.isVisible())
                    return nullptr;
                if (auto* dial = dynamic_cast<juce::Slider*> (&parent))
                    if (surface.getComponentAt (surface.getLocalPoint (dial, dial->getLocalBounds().getCentre())) == dial)
                        return dial;
                for (auto* child : parent.getChildren())
                    if (auto* dial = self (self, *child))
                        return dial;
                return nullptr;
            };
            if (! pedals)
            {
                const auto sound = boardController.liveStack();
                const auto assignments = engine.stompAssignments();
                // Compare the actual cards, including later pages. The Looper quick switches
                // have their own assignments and must not remove effects from this list.
                const auto checkRacks = [&] (const std::vector<int>& expected, const juce::String& step)
                {
                    setBoardMode (BoardMode::Pedalboard);
                    resized();
                    performPedals.refresh();
                    const auto& rack = performPedals.rack();
                    if (! performPedals.isVisible() || ! rack.isVisible() || rack.codes() != expected || ! rack.controlsFit())
                        snapshotIssue = "Pedalboard rack failed " + step;
                    const auto page = rack.codes (true);
                    setBoardMode (BoardMode::Loop);
                    resized();
                    if (! performRack.isVisible() || performRack.codes() != expected || ! performRack.controlsFit()
                        || page.empty() || page != performRack.codes (true))
                        snapshotIssue = "Looper rack failed " + step;
                };
                auto test = sound;
                for (auto& slot : test) slot.bypassed = true;
                FxPresets::applyToInput (engine, project, test);
                engine.setStompAssignments (BoardStomps::appFromVar ({}));
                const std::vector<int> initial { TrackSlot::Amp, TrackSlot::Cab, TrackSlot::Eq1, TrackSlot::Eq2, TrackSlot::Room };
                checkRacks (initial, "with all effects bypassed");
                test[TrackSlot::Amp].bypassed = false;
                FxPresets::applyToInput (engine, project, test);
                engine.setStompAssignment (BoardMode::Loop, BoardSlot::Stomp, TrackSlot::Room);
                checkRacks (initial, "after a Looper assignment and an effect toggle");
                engine.setStompAssignment (BoardMode::Pedalboard, BoardSlot::B, TrackSlot::Amp);
                std::vector<int> reassigned { TrackSlot::Cab, TrackSlot::Eq1, TrackSlot::Eq2, TrackSlot::Phaser, TrackSlot::Room };
                checkRacks (reassigned, "after reassigning B");
                engine.setInputInserts (std::make_unique<RackInsert>());
                reassigned.push_back (BoardStomps::kPluginBase);
                reassigned.push_back (BoardStomps::kPluginBase + 1);
                checkRacks (reassigned, "with a bypassed plug-in");
                engine.setStompAssignment (BoardMode::Pedalboard, BoardSlot::B, BoardStomps::kPluginBase + 1);
                // B now controls the second insert. Amp returns and Phaser stays in the rack.
                checkRacks ({ TrackSlot::Amp, TrackSlot::Cab, TrackSlot::Eq1, TrackSlot::Eq2,
                              TrackSlot::Phaser, TrackSlot::Room, BoardStomps::kPluginBase }, "with a plug-in on B");
                engine.setInputInserts (nullptr);
                for (auto slot : BoardStomps::kPedalboardSlots)
                    engine.setStompAssignment (BoardMode::Pedalboard, slot, BoardStomps::kNone);
                performRack.refresh();
                auto* first = findDial (findDial, surface);
                if (first)
                {
                    const auto before = boardController.liveStack();
                    const auto scroll = [] (juce::Slider& dial, float direction)
                    {
                        const auto point = dial.getLocalBounds().getCentre().toFloat();
                        const auto now = juce::Time::getCurrentTime();
                        juce::MouseWheelDetails wheel {};
                        wheel.deltaY = direction;
                        dial.mouseWheelMove (juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(),
                            point, {}, 0, 0, 0, 0, 0, &dial, &dial, now, point, now, 0, false), wheel);
                    };
                    scroll (*first, -1);
                    auto* second = findDial (findDial, surface);
                    if (! second || second == first) snapshotIssue = "Wheel did not page through rack effects";
                    const auto page = performRack.codes (true);
                    checkRacks (performRack.codes(), "while paging");
                    if (performRack.codes (true) != page) snapshotIssue = "Changing modes lost the rack page";
                    if (second) scroll (*second, 1);
                    if (findDial (findDial, surface) != first || boardController.liveStack() != before)
                        snapshotIssue = "Paging the rack changed the sound or lost the first effect";
                }
                else snapshotIssue = "Busy rack has no reachable knob";
                engine.setStompAssignments (assignments);
                FxPresets::applyToInput (engine, project, sound);
                performRack.refresh();
            }
            if (which.contains ("plugins"))
            {
                engine.setInputInserts (std::make_unique<RackInsert>());
                if (pedals) performPedals.refresh(); else performRack.refresh();
            }
            if (auto* dial = findDial (findDial, surface))
            {
                const auto before = boardController.liveStack();
                const auto original = dial->getValue();
                if (! dial->getTitle().contains (" / ") || ! dial->getTooltip().startsWith (dial->getTitle())
                    || ! dial->getTextFromValue (original).startsWith (dial->getTitle()))
                    snapshotIssue = "Perform knob tooltip must identify the effect and parameter";
                dial->setValue (original == dial->getMinimum() ? dial->getMaximum() : dial->getMinimum(), juce::sendNotificationSync);
                if (boardController.liveStack() == before)
                    snapshotIssue = "Perform rack knob did not change Input FX";
                dial->setValue (original, juce::sendNotificationSync);
                if (pedals) performPedals.refresh(); else performRack.refresh();
            }
            else
                snapshotIssue = "No reachable knob in the Perform rack";
        }
        return createComponentSnapshot (getLocalBounds(), true, snapshotScale);
    }
    if (which == "midi-edit" || which == "midi-edit-song" || which == "midi-edit-plugin")
    {
        // the piano roll at the window's size: a two-bar loop (a chord held over its end, a melody of
        // mixed velocities), an eight-bar Multitrack take, or a loop whose plugin is not here (read-only)
        const bool loop = which != "midi-edit-song";
        const double beat = 24000.0;
        auto clip = std::make_shared<MidiClip>();
        clip->cyclic = loop;
        clip->length = (int64_t) (beat * (loop ? 8 : 32));
        clip->instrument = which == "midi-edit-plugin" ? juce::String() : juce::String ("ep-tine");
        clip->instrumentName = which == "midi-edit-plugin" ? juce::String ("Analog Poly") : juce::String ("Tine EP");
        std::vector<uint32_t> chosen;
        const int chord[] = { 48, 55, 60, 64 };
        for (int bar = 0; bar < (loop ? 2 : 8); ++bar)
        {
            const auto at = (int64_t) (beat * 4 * bar);
            for (int k = 0; k < 4; ++k)
                MidiEdit::addNote (*clip, at + (loop && bar == 1 ? (int64_t) (beat * 2) : 0), (int64_t) (beat * 3.5),
                                   chord[k] + (bar % 4 == 1 ? 5 : bar % 4 == 2 ? 7 : bar % 4 == 3 ? 2 : 0), 70 + 8 * k);
            const int melody[] = { 72, 74, 76, 79, 76, 74 };
            for (int k = 0; k < 6; ++k)
            {
                const auto id = MidiEdit::addNote (*clip, at + (int64_t) (beat * 0.5 * (k + 1) + (k == 3 ? 900 : 0)),
                                                   (int64_t) (beat * (k == 5 ? 1.0 : 0.45)), melody[k] + (bar % 2), 40 + 14 * k);
                if (bar == 0 && (k == 2 || k == 3))
                    chosen.push_back (id);
            }
        }
        auto target = std::make_unique<MidiEditTarget>();
        target->title = loop ? juce::String ("Keys / Verse") : juce::String ("Tine piano with a long track name");
        target->rate = 48000.0;
        target->grid.beat = beat;
        target->load = [clip] { return std::make_shared<MidiClip> (*clip); };
        target->blocked = [] { return juce::String(); };
        target->revision = [] { return (uint64_t) 1; };
        target->apply = [] (std::shared_ptr<const MidiAudio>, juce::String&) { return true; };
        if (loop)
            target->sound = [clip, plugin = which == "midi-edit-plugin"] (const std::shared_ptr<MidiRender::Sound>&, juce::String& error)
            {
                auto sound = std::make_shared<MidiRender::Sound>();
                sound->id = clip->instrument;
                sound->name = clip->instrumentName;
                sound->macros = clip->macros;
                if (plugin)
                {
                    error = "This track's sound needs Analog Poly, not on this computer: the notes are read-only.";
                    sound = nullptr;
                }
                return sound;
            };
        const auto playhead = clip->length * 3 / 8;
        target->playhead = [playhead] { return playhead; };
        MidiEditor editor (std::move (target));
        editor.setVisible (true);
        editor.setSize (getWidth(), getHeight());
        editor.select (chosen);
        if (const auto problem = editor.layoutProblem(); problem.isNotEmpty())
            snapshotIssue = which + ": " + problem;
        // the keys: Delete removes the selection (nothing on a read-only take), Cmd/Ctrl+Z brings it back
        const auto count = editor.clip().notes.size();
        const auto pitch = editor.clip().find (chosen.front())->pitch;
        editor.keyPressed (juce::KeyPress (juce::KeyPress::upKey));
        const bool readOnly = which == "midi-edit-plugin";
        if (editor.clip().find (chosen.front())->pitch != (readOnly ? pitch : pitch + 1))
            snapshotIssue = which + ": the up arrow did not transpose the selection";
        editor.keyPressed (juce::KeyPress ('Z', juce::ModifierKeys::commandModifier, 0));
        editor.keyPressed (juce::KeyPress (juce::KeyPress::deleteKey));
        if (editor.clip().notes.size() != (readOnly ? count : count - chosen.size()))
            snapshotIssue = which + ": Delete did not remove the selection";
        editor.keyPressed (juce::KeyPress ('Z', juce::ModifierKeys::commandModifier, 0));
        if (editor.clip().notes.size() != count || editor.clip().find (chosen.front())->pitch != pitch)
            snapshotIssue = which + ": undo did not bring the notes back";
        editor.select (chosen);
        return editor.createComponentSnapshot (editor.getLocalBounds(), true, snapshotScale);
    }
    if (which == "board" || which == "tuner")
    {
        auto& overlay = which == "board" ? static_cast<juce::Component&> (board)
                                         : static_cast<juce::Component&> (tuner);
        overlay.setVisible (true);
        return createComponentSnapshot (getLocalBounds(), true, snapshotScale);
    }

    std::unique_ptr<juce::Component> panel;
    if (which == "midi")
        panel = std::make_unique<MidiLearnPanel> (engine);
    else if (which == "mixer" || which.startsWith ("mixer-"))
    {
        if (which == "mixer-song")
        {
            song.addTrack ("Room microphone");
            song.addTrack ("Tine piano with a long track name");
            engine.setSongTrackInput (0, 1, false);
            song.setInstrumentPreset (1, InstrumentPresets::indexOf ("ep-tine"));
            setAppMode (true, false);
        }
        if (which == "mixer-click")
        {
            engine.addClickTrack();
            engine.process (nullptr, 0, nullptr, 0, 128);
        }
        pluginLibrary = std::make_unique<PluginLibrary> (juce::File());
        if (which == "mixer-plugins")
            for (const auto* label : { "Analog Echo", "Chamber", "Console EQ", "Stereo Compressor", "Tape Drive" })
            {
                juce::PluginDescription effect;
                effect.name = label;
                effect.manufacturerName = "Studio Tools";
                effect.pluginFormatName = "VST3";
                effect.fileOrIdentifier = label;
                pluginLibrary->catalog.setScanResult ("VST3", label, 0, { effect });
            }
        plugins = std::make_unique<PluginHost> (engine, project, *pluginLibrary, boardController);
        auto preview = std::make_unique<MixerPanel> (engine, project, deviceManager);
        preview->setVisible (true);   // JUCE hit testing requires a visible root, even when rendering offscreen
        preview->onStackChanged = [this] (MixerStripKind kind, int index) { project.applyFxStack (engine, kind, index); };
        juce::BigInteger enabledInputs;
        enabledInputs.setRange (0, 8, true);
        preview->setPreviewChannels ("Scarlett 8i6 USB (rehearsal rack audio interface)",
                                     { "Guitar Hi-Z", "Room microphone", "Bass DI", "Keys left", "Keys right",
                                       "Percussion", "S/PDIF left", "S/PDIF right", "Loopback left", "Loopback right" },
                                     { "Main left", "Main right", "Phones left", "Phones right", "S/PDIF left", "S/PDIF right" },
                                     enabledInputs);
        preview->selectStrip (MixerStripKind::Track, 0);
        // Snapshot checks use real controls and hit testing. The private catalog never
        // loads, scans or writes the user's plugins.
        const auto control = [&] (const juce::String& title) -> juce::Component*
        {
            const auto find = [&] (auto&& self, juce::Component& parent) -> juce::Component*
            {
                for (auto* child : parent.getChildren())
                    if (child->isVisible())
                    {
                        if (child->getTitle() == title)
                            return child;
                        if (auto* match = self (self, *child))
                            return match;
                    }
                return nullptr;
            };
            return find (find, *preview);
        };
        const auto press = [&] (const juce::String& title)
        {
            auto* button = dynamic_cast<juce::Button*> (control (title));
            if (button == nullptr || ! button->isEnabled() || ! button->onClick
                || preview->getComponentAt (preview->getLocalPoint (button, button->getLocalBounds().getCentre())) != button)
            {
                if (snapshotIssue.isEmpty()) snapshotIssue = "Mixer control unreachable: " + title;
                return;
            }
            button->onClick();
        };
        if (which.startsWith ("mixer-playback"))
        {
            auto check = [&] (bool ok, const char* problem)
            {
                if (! ok && snapshotIssue.isEmpty()) snapshotIssue = problem;
            };
            const auto input = project.inputFx;
            project.trackNames[0] = "Fingerpicked guitar with a very long track name";
            const auto openStack = [&]
            {
                preview->setStackOnly (true);
                preview->setSize (getWidth() <= 1000 ? 380 : 444, getWidth() <= 1000 ? 380 : 418);
                preview->selectStrip (MixerStripKind::Track, 0);
            };
            openStack();
            check (control ("Show group buses") == nullptr && control ("Track instrument") == nullptr
                   && control ("Effect plugins") == nullptr && control ("Input FX trim") == nullptr,
                   "Playback editor exposed the live mixer");
            press ("Edit Delay");
            check (project.playbackFx[0].empty(), "Inspecting an effect changed playback");
            press ("Enable Delay");
            check (! project.playbackFx[0].empty() && ! project.playbackFx[0][TrackSlot::Delay].bypassed
                   && project.inputFx == input, "Delay escaped the playback stack");
            const auto editedStack = project.playbackFx[0];
            preview->selectStrip (MixerStripKind::Track, 1);
            check (project.playbackFx[1].empty() && control ("Edit Whammy") != nullptr, "Playback FX followed the selection");
            preview->selectStrip (MixerStripKind::Track, 0);
            check (project.playbackFx[0] == editedStack && control ("Edit Whammy") == nullptr, "Playback override was lost");
            press ("Reset playback FX");
            check (project.playbackFx[0].empty() && project.inputFx == input, "Reset changed the input sound");
            preview->setStackOnly (false);
            preview->setSize (920, 640);
            preview->selectStrip (MixerStripKind::Track, 0);
            check (control ("Show group buses") != nullptr && control ("Track instrument") != nullptr, "Mixer did not return");
            openStack();
            if (which == "mixer-playback")
            {
                press ("Enable Delay");
                press ("Edit Delay");
            }
        }
        if (which == "mixer-click")
            preview->setSize (2000, 744);
        if (which == "mixer" || which == "mixer-compact")
        {
            if (which == "mixer-compact")
                preview->setSize (820, 586);
            const auto old = project.inputFx;
            const auto check = [&] (bool ok, const char* issue)
            {
                if (! ok && snapshotIssue.isEmpty()) snapshotIssue = issue;
            };
            check (control ("Wet mix") == nullptr, "FX stack must start collapsed");
            check (control ("Edit Whammy") == nullptr, "Bypassed factory slots crowded the FX stack");
            press ("Browse effects");
            check (control ("Edit Whammy") != nullptr, "FX browser omitted bypassed slots");
            press ("Browse effects");
            press ("Edit Delay");
            check (project.inputFx == old && control ("Feedback") != nullptr, "Selecting Delay must only change the editor");
            press ("Enable Delay");
            check (project.inputFx != old, "Input FX bypass did not change");
            press ("Enable Delay");
            check (project.inputFx == old, "Bypass did not restore the same input chain");
            press ("Edit Delay");
            check (control ("Wet mix") == nullptr, "Clicking a second time must collapse the editor");
            press ("Enable Delay");
            check (control ("Wet mix") == nullptr, "Power must not expand the editor");
            press ("Enable Delay");
            preview->selectStrip (MixerStripKind::Track, 0);
        }
        if (which == "mixer-bus" || which == "mixer-inserts")
        {
            press ("Show group buses");
            press ("Bus FX 1");
            press ("Add Delay");
            press ("Browse effects");
            press ("Add Compressor");
            press ("Edit Compressor");
            press ("Move effect earlier");
            press ("Browse effects");
            press ("Add Reverb");
            press ("Edit Reverb");
            press ("Remove effect");
            const auto& stack = project.busFx[0];
            if (snapshotIssue.isEmpty() && (stack.size() != 2 || stack[0].type != FxType::Compressor || stack[1].type != FxType::Delay))
                snapshotIssue = "Mixer inserts not added, moved and removed in order";
            press ("Show group buses");
            if (which == "mixer-bus")
                press ("Browse effects");
        }
        if (which == "mixer-plugins")
        {
            press ("Effect plugins");
            press ("Browse plugins");
            auto* search = dynamic_cast<juce::TextEditor*> (control ("Find an effect"));
            auto* list = dynamic_cast<juce::ListBox*> (control ("Effect plugins list"));
            if (search != nullptr && list != nullptr)
            {
                search->setText ("no-match", false);
                search->onTextChange();
                if (list->getListBoxModel()->getNumRows() != 0 || list->isVisible())
                    snapshotIssue = "An empty plugin search left stale results";
                search->setText ("echo studio", false);
                search->onTextChange();
                if (list->getListBoxModel()->getNumRows() != 1)
                    snapshotIssue = "Plugin search should match name and manufacturer together";
                search->setText ("VST3", false);
                search->onTextChange();
                if (list->getListBoxModel()->getNumRows() != 5)
                    snapshotIssue = "Plugin search should match format";
                search->keyPressed (juce::KeyPress (juce::KeyPress::downKey));
                if (list->getSelectedRow() != 1)
                    snapshotIssue = "Plugin search arrow key did not select the next effect";
            }
            else if (snapshotIssue.isEmpty())
                snapshotIssue = "Mixer plugin browser missing";
        }
        if (which == "mixer-instrument")
        {
            // the Instrument slot at the top of an instrument track's FX
            InstrumentTracks::chooseSlot (engine, project, 1, InstrumentPresets::indexOf ("ladder-lead"));
            project.trackNames[1] = "Mono lead";
            preview->setSize (1240, 820);
            preview->selectStrip (MixerStripKind::Track, 1);
            preview->refreshFromProject();
            press ("Track instrument");
        }
        if (which == "mixer-vocal")
        {
            // VOX on a microphone track: its chain, its styles, the vocoder's controls
            project.setVocalStack (engine, 1, VocalStyles::all()[1].stack);
            preview->setSize (1240, 820);
            preview->selectStrip (MixerStripKind::Track, 1);
            press ("Edit Vocoder");
            if (control ("Key") == nullptr || control ("Effect plugins") != nullptr)
                snapshotIssue = "The vocal chain is not what the mixer edits";
        }
        if (which == "mixer-input")
        {
            // the looper's one chain: its input, trim, plugins and effects
            preview->setSize (1240, 820);
            preview->selectStrip (MixerStripKind::Input, 0);
            preview->refreshFromProject();
        }
        if (which == "mixer-song")
        {
            preview->setSize (1240, 820);
            preview->selectStrip (MixerStripKind::SongTrack, 1);
            preview->refreshFromProject();
        }
        if (which == "mixer-stream")
        {
            engine.streamParams().destination.store (2);
            preview->setSize (860, 820);
            preview->showStream();
        }
        panel = std::move (preview);
    }
    else if (which == "metronome")
        panel = std::make_unique<MetronomePanel> (engine, deviceManager);
    else if (which == "about")
    {
        panel = std::make_unique<AboutPanel>();
        panel->setSize (520, 400);
    }
    else
        panel = std::make_unique<SettingsPanel> (deviceManager, engine, midiRouter);
    if (panel->getWidth() == 0)
        panel->setSize (which == "midi" ? 1180 : 860, which == "midi" ? 760 : 820);
    return panel->createComponentSnapshot (panel->getLocalBounds(), true, snapshotScale);
}

int MainComponent::fillSnapshotSong()
{
    // a scene at bar 1, a loop stretched to repeat, one reversed and muted, one with fades, one selected
    const auto bar = song.barSamples();
    const auto length = song.clipLength (1, 1);
    song.addScene (0, 0);
    song.addClip (0, 1, 0, bar, 0);
    const auto stretched = song.addClip (1, 1, 1, 2 * bar, 2 * length);
    if (const auto id = song.addClip (2, 2, 2, 4 * bar, 0); id != 0)
        if (const auto* item = song.find (id))
        {
            auto copy = *item;
            copy.reverse = true;
            copy.muted = true;
            song.update (copy);
        }
    const auto faded = song.addClip (3, 1, 3, 3 * bar, 0);
    if (const auto* item = song.find (faded))
    {
        auto copy = *item;
        copy.fadeIn = item->length / 3;
        copy.fadeOut = item->length / 2;
        song.update (copy);
    }
    // a scene dropped on a lane: expanded (one sub-row per loop) on lane 0, collapsed on lane 1
    const auto collapsed = song.addSceneStack (1, 1, 4 * bar);
    const auto opened = song.addSceneStack (2, 0, 3 * bar);
    if (! opened.empty())
        if (const auto* item = song.find (opened.front()))
        {
            auto copy = *item;
            copy.gain = 0.6f;
            copy.pan = -0.5f;
            song.update (copy);
            songView.setStackExpanded (item->stack, true);
        }
    (void) collapsed;
    songView.setSelection ({ stretched });
    songView.locate (bar * 3 / 2);
    return faded;
}

void MainComponent::prepareSnapshotDemo()
{
    constexpr int demoTracks = 4;
    engine.setMaxClipSeconds (5.0);
    engine.prepare (48000.0, 512, 2, 0);
    Command gridSize;
    gridSize.type = Command::Type::SetGridSize;
    gridSize.track = demoTracks;
    gridSize.scene = kDefaultSceneCount;
    engine.post (gridSize);
    engine.process (nullptr, 0, nullptr, 0, 0);
    project.trackNames[0] = "Fingerpicked guitar";
    project.trackNames[1] = "Electric bass and octave doubles";
    project.trackNames[2] = "Hand percussion";
    project.trackNames[3] = "Room and harmonics";
    project.sceneNames[0] = "Intro";
    project.sceneNames[1] = "Verse";
    project.sceneNames[2] = "Wide chorus";
    project.sceneNames[3] = "Breakdown";
    project.sceneNames[4] = "Long ambient bridge";
    juce::BigInteger demoInputs;
    demoInputs.setRange (0, 2, true);
    grid.setChannelNames ({ "Guitar Hi-Z", "Room Mic" }, { "Left", "Right" }, demoInputs);
    songView.setChannelNames ({ "Guitar Hi-Z", "Room Mic" }, { "Left", "Right" }, demoInputs);

    std::vector<float> sample (96000);
    const float* channels[] { sample.data() };
    for (int track = 0; track < demoTracks; ++track)
        for (int scene = 0; scene < 5 - track; ++scene)
        {
            const double base = 82.4 * (1.0 + 0.25 * track + 0.14 * scene);
            for (size_t i = 0; i < sample.size(); ++i)
            {
                const auto t = (double) i / 48000.0;
                const auto envelope = std::exp (-5.0 * std::fmod (t, 0.13 + 0.11 * track));
                sample[i] = (float) (0.67 * envelope * std::sin (juce::MathConstants<double>::twoPi * t * base));
            }
            engine.installClip (track, scene, channels, 1, (int64_t) sample.size(), 0.0, 1 + scene % 3);
        }
    project.clipNames[0][0] = "Fingerpicked guitar";
    project.clipNames[1][0] = "Low bass";
    project.clipNames[0][1] = "Long name for the verse guitar take";
    FxPresets::applyToInput (engine, project, FxPresets::factory()[2].stack);   // Lead: drive, amp, cab, delay, reverb
    project.busNames[0] = "Guitar and bass group";
    engine.trackParams (0).outputBus.store (0);
    engine.trackParams (1).outputBus.store (0);

    engine.postAction (Action::LaunchScene);
    for (int i = 0; i < 103; ++i)
        engine.process (nullptr, 0, nullptr, 0, 128);
    engine.trackParams (0).inputMeter.peakLeft.store (0.3f);
    timerCallback();
}

void MainComponent::saveSettings()
{
    if (snapshotMode)
        return;
    // the running device's rate, buffer and channel masks, also when the driver changed them
    if (auto xml = audio::deviceStateToSave (deviceManager))
        settings.audioDeviceState = xml->toString();
    settings.midiMappings = engine.mapping().toVar();
    settings.wantedMidiInputs = midiRouter.getWantedNames();
    settings.knownMidiInputs = midiRouter.getKnownNames();
    // each keyboard's layout and learned map, by device
    if (! settings.keyboardControls.isObject() || settings.keyboardControls.hasProperty ("controls"))
        settings.keyboardControls = juce::var (new juce::DynamicObject());
    for (int p = 0; p < KeyboardHub::kMaxKeyDevices; ++p)
        if (const auto it = keyboardKeys.find (engine.keyboardHub().getDevice (p)); it != keyboardKeys.end() && it->second.isNotEmpty())
        {
            auto* all = settings.keyboardControls.getDynamicObject();
            // drop the entry an older group key left behind: the new key replaces it
            juce::Array<juce::Identifier> stale;
            for (const auto& prop : all->getProperties())
                if (prop.name.toString() != it->second
                     && MidiDuplicateFilter::deviceOf (prop.name.toString()).equalsIgnoreCase (it->second))
                    stale.add (prop.name);
            for (const auto& name : stale)
                all->removeProperty (name);
            all->setProperty (juce::Identifier (it->second), engine.keyboardHub().toVar (p));
        }
    settings.calibrationMs = engine.transport().calibrationMs.load();
    settings.feedback = engine.transport().feedback.load();
    settings.inputMonitorLevel = engine.getInputMonitorLevel();
    settings.lastProject = project.folder.getFullPathName();
    const auto saved = settings.save();
    if (! saved && ! settingsSaveFailed)
        showError ("Could not save settings to " + AppSettings::defaultFile().getFullPathName());
    settingsSaveFailed = ! saved;
}

//==============================================================================
juce::File MainComponent::projectsRoot() const
{
    if (juce::File::isAbsolutePath (settings.projectsDirectory))
        return juce::File (settings.projectsDirectory);
    return juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("LoopMind Projects");
}

void MainComponent::chooseProjectsRoot()
{
    chooser = std::make_unique<juce::FileChooser> ("Default project folder", projectsRoot());
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                         [this] (const juce::FileChooser& fc)
    {
        const auto dir = fc.getResult();
        if (! dir.isDirectory()) return;
        settings.projectsDirectory = dir.getFullPathName();
        saveSettings();
        showError ("Projects: " + settings.projectsDirectory);
    });
}

void MainComponent::beginWrite (std::unique_ptr<ProjectWriter> task, std::function<void (ProjectWriter&)> finished)
{
    if (! task->startThread (juce::Thread::Priority::low))
    {
        task->error = "Could not start the project writer";
        finished (*task);
        return;
    }
    writer = std::move (task);
    afterWrite = std::move (finished);
}

bool MainComponent::midiEditPending() const
{
    const auto edits = midiEdits();
    return std::any_of (edits.begin(), edits.end(), [] (const auto* edit) { return edit != nullptr && edit->editPending(); });
}

void MainComponent::whenEditsAreIn (std::function<void (bool)> next)
{
    if (! midiEditPending())
        return next (true);
    if (editsWait)
        return next (false);
    editsWait = std::move (next);
    editsWaitSince = editsBlockAt = juce::Time::getMillisecondCounterHiRes();
    editsBlock = engine.transport().blocksProcessed.load();
}

void MainComponent::serviceEditsWait()
{
    if (! editsWait || editsAsked || writer)
        return;
    if (! canChangeProject())
        return endEditsWait (false);
    if (! midiEditPending())
        return endEditsWait (true);
    // An edit needs a running device to reach its loop, and an editor's own timer.
    const auto now = juce::Time::getMillisecondCounterHiRes();
    if (const auto block = engine.transport().blocksProcessed.load(); block != editsBlock)
    {
        editsBlock = block;
        editsBlockAt = now;
    }
    juce::StringArray stuck;
    for (const auto* edit : midiEdits())
        if (edit != nullptr && edit->editPending()
            && (! edit->editOnItsWay() || now - editsBlockAt > 2000.0 || now - editsWaitSince > 30000.0))
            stuck.add (edit->target().title + ": " + (edit->editOnItsWay() && now - editsBlockAt > 2000.0 ? juce::String ("the audio device is not running.")
                                                                                                         : edit->status()));
    if (stuck.isEmpty())
    {
        showError ("Putting the MIDI edit in the loop...");
        return;
    }
    editsAsked = true;
    juce::AlertWindow::showAsync (juce::MessageBoxOptions().withIconType (juce::MessageBoxIconType::WarningIcon)
                                      .withTitle ("Save without the last MIDI edit?")
                                      .withMessage ("The notes in the MIDI editor are not in the audio yet, so they will not be in the saved project.\n\n"
                                                    + stuck.joinIntoString ("\n"))
                                      .withButton ("Save without it").withButton ("Cancel").withAssociatedComponent (this),
        [safe = juce::Component::SafePointer<MainComponent> (this)] (int answer)
        {
            if (! safe)
                return;
            if (answer == 1)
                for (auto* edit : safe->midiEdits())
                    if (edit != nullptr)
                        edit->leaveOut();
            safe->endEditsWait (answer == 1);
        });
}

void MainComponent::endEditsWait (bool go)
{
    editsAsked = false;
    if (const auto next = std::exchange (editsWait, nullptr))
        next (go);
    if (writer == nullptr)   // (else once that is written)
        if (const auto action = std::exchange (queuedAction, nullptr))
            action();
}

bool MainComponent::checkpoint (bool report)
{
    if (project.loadPending || ! engine.installsApplied() || updateSession().recording)
    {
        if (report) showError ("Waiting for audio changes to finish");
        return false;
    }
    const auto fingerprint = clipFingerprint();
    if (history.current() && historyVersion == editVersion && historyFingerprint == fingerprint) return true;
    MidiTakes::service (engine, project);   // (the notes of what was played or undone since the last tick)
    juce::String error;
    if (! history.push (engine, project, error))
    {
        if (report) showError (error);
        return false;
    }
    historyVersion = editVersion;
    historyFingerprint = fingerprint;
    return true;
}

void MainComponent::serviceHistory()
{
    if (project.loadPending)
    {
        if ((uint32_t) (engine.transport().blocksProcessed.load() - project.loadBlock) < 2u) return;
        project.loadPending = false;
        if (restoringHistory)
        {
            restoringHistory = false;
            historyFingerprint = clipFingerprint();
            mixerEdited = historyVersion != editVersion || savedHistory.lock().get() != history.current();
            if (! mixerEdited) markSessionSaved();
            return;
        }
        history.reset();
        markSessionSaved();
    }
    if (history.current() && juce::ModifierKeys::getCurrentModifiers().isAnyMouseButtonDown()) return;
    const bool first = ! history.current();
    // A pedal or a knob on a fader or a pan is one step when it rests, not one per tick. Save and
    // Undo take a checkpoint of their own at once.
    const bool resting = faderRest.resting (faderFingerprint (engine), juce::Time::getMillisecondCounterHiRes());
    if (! first && historyVersion == editVersion && ! resting) return;
    if (checkpoint (false) && first && ! mixerEdited) savedHistory = history.mark();
}

void MainComponent::deleteLoopTrack (int track, bool confirmed)
{
    const auto& ts = engine.transport();
    const int count = ts.numTracks.load();
    if (engine.trackSlots().number() <= 1 || ! engine.trackUsed (track) || confirming || naming || ! canChangeProject()) return;
    if (grid.editingLoops() || ! project.pendingMoves.empty() || pendingMixerTrack >= 0)
    {
        showError ("Finish the loop edit before deleting a track.");
        return;
    }
    serviceHistory();
    if (! checkpoint (true)) return;

    const auto name = project.trackNames[(size_t) track];
    int clips = 0, unseen = 0;
    for (int s = 0; s < ts.numScenes.load(); ++s)
        if (engine.slotStatus (track, s).getState() != ClipState::Empty) ++clips;
    for (const auto& entry : project.unloadedClips)
        if ((int) entry.getProperty ("track", -1) == track) ++unseen;
    clips += unseen;

    // A track with no loops only frees its slot: the transport and the pedalboard run on.
    if (clips == 0)
    {
        grid.removeEmptyTrack (track);
        return;
    }
    const bool playing = updateSession().transportRunning;
    if (! confirmed && (clips > 0 || playing))
    {
        confirming = true;
        juce::String message = "Delete " + name.quoted();
        if (clips > 0) message << " and " << clips << (clips == 1 ? " loop" : " loops");
        message << "?";
        if (unseen > 0) message << " " << unseen << " could not be loaded and " << (unseen == 1 ? "is" : "are") << " not in the grid.";
        if (playing) message << " Playback will stop.";
        message << " Undo restores the track.";
        const juce::Component::SafePointer<MainComponent> safe (this);
        juce::AlertWindow::showAsync (juce::MessageBoxOptions().withIconType (juce::MessageBoxIconType::QuestionIcon)
                                        .withTitle ("Delete track?").withMessage (message)
                                        .withButton ("Delete").withButton ("Cancel").withAssociatedComponent (this),
            [safe, track, count, name, before = clipFingerprint(), version = editVersion] (int result)
            {
                if (! safe) return;
                safe->confirming = false;
                if (result != 1) return;
                if (safe->engine.transport().numTracks.load() != count || safe->project.trackNames[(size_t) track] != name
                    || safe->editVersion != version || safe->clipFingerprint() != before)
                    return safe->showError ("The project changed. Choose Delete track again.");
                safe->deleteLoopTrack (track, true);
            });
        return;
    }
    juce::String error;
    if (! history.deleteLoopTrack (track, engine, project, error)) return showError (error);
    restoringHistory = true;
    selectMixerTrack (history.current()->track);
    edited();
    historyVersion = editVersion;
    showError ("Deleted " + name + ". Undo restores it.");
}

void MainComponent::moveLoopTrack (int from, int to)
{
    if (engine.transport().running.load())
    {
        showError ("Stop playback to reorder tracks.");
        return;
    }
    if (confirming || naming || ! canChangeProject()) return;
    if (grid.editingLoops() || ! project.pendingMoves.empty() || pendingMixerTrack >= 0)
    {
        showError ("Finish the loop edit before reordering tracks.");
        return;
    }
    serviceHistory();
    if (! checkpoint (true)) return;
    const auto name = project.trackNames[(size_t) from];
    const auto places = engine.trackSlots().moved (from, to);
    juce::String error;
    if (! history.moveLoopTrack (from, to, engine, project, error)) return showError (error);
    restoringHistory = true;
    song.looperTracksMoved (places);
    selectMixerTrack (history.current()->track);
    edited();
    historyVersion = editVersion;
    showError ("Moved " + name + " to track " + juce::String (to + 1));
}

void MainComponent::undoProject (bool redo)
{
    if (! canChangeProject() || confirming || naming) return;
    serviceHistory();
    if (! checkpoint (true)) return;
    juce::String error;
    if (! history.step (redo, engine, project, error)) { showError (error); return; }
    restoringHistory = true;
    song.projectLoaded();
    boardController.projectChanged();
    selectMixerTrack (history.current()->track);
    edited();
    historyVersion = editVersion;
    showError (redo ? "Redid project edit" : "Undid project edit");
}

void MainComponent::startExport (bool stems)
{
    if (exporter) { showError ("Export already in progress"); return; }
    if (! canChangeProject()) return;
    chooser = std::make_unique<juce::FileChooser> ("Choose export folder", projectsRoot());
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
        [this, stems, multitrack = engine.appMode() == AppMode::Song, scene = engine.transport().selectedScene.load()]
        (const juce::FileChooser& dialog)
        {
            const auto directory = dialog.getResult();
            if (! directory.isDirectory()) return;
            if (exporter) { showError ("The stems are being written. Export again when they are done."); return; }
            if (! canChangeProject()) return;
            juce::String error;
            if (! engine.installsApplied()) { showError ("Wait for the imported audio to finish loading before exporting"); return; }
            auto state = ProjectState::capture (engine, project, history.current(), error);
            if (! state) { showError (error); return; }
            auto job = std::make_unique<ProjectExport>();
            if (! job->prepare (*state, multitrack, scene, stems, directory)) { showError (job->error); return; }
            if (! job->startThread (juce::Thread::Priority::low)) { showError ("Could not start export"); return; }
            exporter = std::move (job);
            exportIsStems = false;
            showError (stems ? "Exporting stems..." : "Exporting mix...");
        });
}

bool MainComponent::startStems (std::shared_ptr<ProjectState> saved, const juce::File& folder)
{
    if (saved == nullptr || ! (bool) saved->settings.getProperty ("equalStems", false) || saved->song.empty())
        return true;
    if (exporter)
    {
        std::erase_if (stemsDue, [&folder] (const auto& due) { return due.first == folder; });
        stemsDue.emplace_back (folder, std::move (saved));
        return true;
    }
    if (stemsWritten.lock() == saved && stemsFolder == folder && folder.getChildFile ("Stems").isDirectory())
        return true;   // nothing changed since they were written
    auto job = std::make_unique<ProjectExport>();
    job->keepEqual();
    if (! job->prepare (*saved, true, 0, true, folder)) { showError ("Saved, but stems not updated: " + job->error); return false; }
    if (! job->startThread (juce::Thread::Priority::low)) { showError ("Saved, but stems not updated"); return false; }
    exporter = std::move (job);
    exportIsStems = true;
    stemsWritten = saved;
    stemsFolder = folder;
    return true;
}

void MainComponent::serviceExport()
{
    if (! exporter && quitAfterStems && ! writer && ! confirming && ! naming)
        return requestQuit();   // it waited for one of those
    if (! exporter || exporter->isThreadRunning())
        return;
    const auto job = std::move (exporter);
    const bool stems = std::exchange (exportIsStems, false);
    bool written = job->error.isEmpty();
    if (! stems)
        showError (job->error.isEmpty() ? "Exported " + job->result.getFullPathName() : "Export failed: " + job->error);
    else if (job->error.isEmpty())
        showError ("Stems updated: " + job->summary());
    else
    {
        stemsWritten.reset();
        showError ("Stems not updated: " + job->error);
    }
    while (! exporter && ! stemsDue.empty())
    {
        const auto due = std::move (stemsDue.front());
        stemsDue.erase (stemsDue.begin());
        written = startStems (due.second, due.first) && written;
    }
    if (! written)
        quitAfterStems = false;   // stay open to say so
    if (exporter && written)
        return;
    if (const auto next = std::exchange (afterStems, nullptr))
        next (written);
    if (quitAfterStems)
        requestQuit();
}

void MainComponent::serviceAutosave()
{
    if (writer)
    {
        if (writer->isThreadRunning()) return;
        auto complete = std::move (writer);
        auto finished = std::move (afterWrite);
        finished (*complete);
        if (queuedAction)
        {
            auto action = std::move (queuedAction);
            queuedAction = {};
            action();
        }
        return;
    }
    const auto now = juce::Time::getMillisecondCounterHiRes();
    if (snapshotMode || now < nextAutosave || confirming || naming) return;
    nextAutosave = now + 1000;
    if (project.loadPending) return;
    const auto state = updateSession();
    if (state.recording) return;
    const auto fingerprint = clipFingerprint();
    if (quitAfterStems && quitVersion == editVersion && quitFingerprint == fingerprint)
        return;   // leaving, and what to do with the changes is answered
    if (draft.folder() == juce::File() ? ! state.unsaved
                                       : fingerprint == lastDraftFingerprint && draftVersion == editVersion)
        return;
    nextAutosave = now + 10000;
    juce::String error;
    auto task = std::make_unique<ProjectWriter>();
    if (! draft.prepare (engine, project, projectsRoot(), task->job, error))
    {
        lastDraftFingerprint = ~fingerprint;
        showError ("Autosave failed: " + error);
        return;
    }
    beginWrite (std::move (task), [this, fingerprint, version = editVersion] (ProjectWriter& result)
    {
        if (! result.success)
        {
            showError ("Autosave failed: " + result.error);
            draft.failed();
            lastDraftFingerprint = ~fingerprint;
            nextAutosave = juce::Time::getMillisecondCounterHiRes() + 10000;
            return;
        }
        draft.committed (result.job);
        lastDraftFingerprint = fingerprint;
        draftVersion = version;
    });
}

void MainComponent::clearDraft()
{
    const auto path = draft.folder();
    if (! draft.clear())
        showError ("Kept remaining files in " + path.getFullPathName());
}

void MainComponent::requestQuit()
{
    if (exporter && ! exportIsStems) { showError ("Wait for export to finish before quitting"); return; }
    const auto leave = [this] { clearDraft(); juce::JUCEApplication::quit(); };
    // The first quit waits for running stems. When they are done, or on a second quit that skips
    // them, the answer given then still holds if nothing has changed since.
    if (quitAfterStems && quitVersion == editVersion && quitFingerprint == clipFingerprint() && ! midiEditPending())
    {
        if (writer || confirming || naming) return;   // serviceExport asks again
        quitAfterStems = false;
        if (canChangeProject()) leave();
        return;
    }
    quitAfterStems = false;
    stemsRefused = false;
    confirmLeave ([this, leave]
    {
        if (stemsRefused) return;
        if (! exporter) { leave(); return; }
        quitAfterStems = true;
        quitVersion = editVersion;
        quitFingerprint = clipFingerprint();
        showError ("Finishing the stems. Quit again to skip them.");
    });
}

void MainComponent::confirmLeave (std::function<void()> proceed)
{
    if (confirming || naming || ! canChangeProject()) return;
    if (writer || editsWait)   // (a save that waits for a MIDI edit is this project's, never the next one's)
    {
        if (! queuedAction) queuedAction = [this, proceed] { confirmLeave (proceed); };
        return;
    }
    // A completed manual save may have cleared the changes while we waited.
    // Autosaving a recovery copy never clears the unsaved state.
    if (! updateSession().unsaved)
    {
        proceed();
        return;
    }
    confirming = true;
    auto safe = juce::Component::SafePointer<MainComponent> (this);
    const auto name = project.folder == juce::File() ? juce::String ("this project") : project.folder.getFileName().quoted();
    juce::AlertWindow::showYesNoCancelBox (juce::MessageBoxIconType::NoIcon, "Save project?",
        "Do you want to save " + name + " and all its audio?", "Save", "Don't Save", "Cancel", this,
        juce::ModalCallbackFunction::create ([safe, proceed] (int answer)
    {
        if (! safe) return;
        safe->confirming = false;
        if (answer == 1)
        {
            safe->confirming = true;
            safe->saveProject (false, [safe, proceed] (bool ok)
            {
                if (! safe) return;
                safe->confirming = false;
                if (ok) proceed();
            });
            return;
        }
        if (answer != 2) return;
        safe->confirming = true;
        juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::NoIcon, "Discard changes?",
            "Are you sure? Unsaved changes and this session's recovery copy will be deleted. Previously saved projects will be kept.",
            "Discard", "Cancel", safe.getComponent(), juce::ModalCallbackFunction::create ([safe, proceed] (int result)
        {
            if (! safe) return;
            safe->confirming = false;
            if (result != 1 || ! safe->canChangeProject()) return;
            proceed();
        }));
    }));
}

bool MainComponent::canChangeProject()
{
    const auto take = engine.songRecordStatus();
    if (take.active || take.requested)
    {
        showError ("Stop Multitrack recording before saving or changing projects");
        return false;
    }
    song.serviceRecording();
    if (updateSession().recording)
    {
        showError ("Finish recording the loop before saving or changing projects");
        return false;
    }
    return true;
}

void MainComponent::newProject()
{
    if (! canChangeProject())
        return;
    auto reset = [this]
    {
        if (! canChangeProject()) return;
        engine.song().stop();
        songView.resetLoop();
        engine.removeClickTrack();   // the metronome keeps what the click button shows in this scene
        Command c;
        c.type = Command::Type::ResetAll;
        engine.post (c);
        engine.clipRateChange.clear();   // no clip of the old project is left to convert
        c.type = Command::Type::SetRecordingPreset;
        c.track = (int) LoopMode::Free;
        c.scene = 0;
        c.i64 = 4;
        c.channels = 4;
        engine.post (c);
        ProjectIO::resetMixer (engine, newTrackInput());
        freshTracksFollowInput = true;
        for (int i = 0; i < kMetronomeRouteCount; ++i)   // the app's click destinations, not a project's
            engine.postMetronomeRoute (i, settings.metronomeRoutes[(size_t) i]);
        clearDraft();
        restoringHistory = false;
        project = ProjectInfo();
        project.loadPending = true;   // a save before the reset has applied would write the old clips
        project.loadBlock = engine.transport().blocksProcessed.load();
        song.projectLoaded();
        ProjectIO::installTrackChains (engine, project);   // every track: the whole chain, all off
        ProjectIO::installDefaultTracks (engine, project);   // track 1 audio, track 5 instrument
        boardController.projectChanged();
        boardController.loadStartupSound (true, 0);   // the reset and the slots are applied at the next block
        selectMixerTrack (0);
        mixerEdited = false;
        savedClipFingerprint = 0;   // baseline is captured after reset reaches the engine
    };

    if (writer || editsWait || updateSession().unsaved || draft.folder() != juce::File())
        confirmLeave (reset);
    else
        reset();
}

void MainComponent::openProject()
{
    if (! canChangeProject()) return;
    chooser = std::make_unique<juce::FileChooser> ("Open LoopMind project",
                                                   projectsRoot(), "*.loopmind");
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [this] (const juce::FileChooser& fc)
    {
        openProjectFile (fc.getResult());
    });
}

void MainComponent::openProjectFile (const juce::File& f)
{
    if (! f.existsAsFile() || ! canChangeProject())
        return;
    if (f.getParentDirectory() == draft.folder())
    {
        showError ("This is the current autosave. Use Save to keep it.");
        return;
    }
    if (writer || editsWait || updateSession().unsaved || draft.folder() != juce::File())
        confirmLeave ([this, f] { loadProjectFile (f); });
    else
        loadProjectFile (f);
}

void MainComponent::loadProjectFile (const juce::File& f)
{
    juce::String err;
    // An accepted manifest replaces the engine's tracks even if an audio file is
    // missing. Reset Song selection, arming and history in that case as well.
    auto loaded = std::make_unique<ProjectInfo>();
    // tracks beyond the project's count start on the remembered input (else the first enabled one)
    // and end on its board input; a board input this device lacks or has disabled stays as the
    // project has it and is reported in the open message (project.inputNote)
    const auto usable = [this] (TrackInput input) { return inputUsable (input); };
    const bool complete = ProjectIO::load (engine, *loaded, f.getParentDirectory(), err,
                                           settings.newTrackInput ({ -1, false }, usable), usable);
    if (loaded->folder != juce::File()) songView.resetLoop();
    if (loaded->folder == juce::File())
    {
        showError ("Open: " + err);
        return;
    }
    clearDraft();
    restoringHistory = false;
    project = std::move (*loaded);
    engine.clipRateChange.clear();   // loaded at the device's rate
    freshTracksFollowInput = false;
    song.projectLoaded();
    boardController.projectChanged();
    // a project that brought no sound for the input chain (an old one without audio tracks):
    // the saved default, else Clean
    if (! project.inputFxLoaded)
        boardController.loadStartupSound (false, project.firstTrack);
    selectMixerTrack (0);
    mixerEdited = false;
    markSessionSaved();
    for (int i = 0; i < kMetronomeRouteCount; ++i)
        engine.postMetronomeRoute (i, settings.metronomeRoutes[(size_t) i]);
    auto message = "Opened " + f.getParentDirectory().getFileName();
    if (! complete)
        message << " - " << err;
    if (! project.fxNotes.isEmpty())
        message << " - " << project.fxNotes.joinIntoString ("; ");
    if (project.inputNote.isNotEmpty())
        message << " - " << project.inputNote;
    showError (message);
    if (const auto changed = ProjectMigration::openMessage (project); changed.isNotEmpty())   // (the line above goes after seconds)
        juce::AlertWindow::showAsync (juce::MessageBoxOptions().withIconType (juce::MessageBoxIconType::WarningIcon)
                                          .withTitle ("Check these loops").withMessage (changed)
                                          .withButton ("OK").withAssociatedComponent (this), nullptr);
}

void MainComponent::saveProject (bool saveAs, std::function<void (bool saved)> done)
{
    const auto finished = [done] (bool saved) { if (done) done (saved); };
    quitAfterStems = stemsRefused = false;   // a Save takes back an earlier Discard
    if (! canChangeProject())
    {
        finished (false);
        return;
    }

    if (writer && ! queuedAction)
    {
        queuedAction = [this, saveAs, finished] { saveProject (saveAs, finished); };
        return;
    }
    if (naming || writer || editsWait)
    {
        finished (false);
        return;
    }
    const auto write = [this, finished] (const juce::File& folder)
    {
        if (! canChangeProject()) { finished (false); return; }
        juce::String error;
        auto task = std::make_unique<ProjectWriter>();
        if (! engine.installsApplied())
        {
            showError ("Wait for the imported audio to finish loading before saving");
            finished (false);
            return;
        }
        MidiTakes::service (engine, project);   // (what was played up to now)
        // The state being written can be different from the one showing when I/O completes.
        serviceHistory();
        const auto mark = checkpoint (false) ? history.mark() : std::weak_ptr<ProjectState>();
        const auto stems = project.equalStems ? mark.lock() : nullptr;   // kept until the save is done
        const auto fingerprint = clipFingerprint();
        const auto version = editVersion;
        if (! ProjectIO::prepareSave (engine, project, folder, task->job, error))
        {
            showError ("Save failed: " + error);
            finished (false);
            return;
        }
        task->job.requireNewFolder = folder != project.folder;
        showError ("Saving " + folder.getFileName());
        beginWrite (std::move (task), [this, folder, finished, mark, stems, fingerprint, version] (ProjectWriter& result)
        {
            if (! result.success)
            {
                showError ("Save failed: " + result.error);
                finished (false);
                return;
            }
            project.folder = folder;
            project.saveAsCopy = false;
            savedClipFingerprint = fingerprint;
            mixerEdited = version != editVersion;
            const bool current = ! updateSession().recording && ! updateSession().unsaved;
            savedHistory = mark;
            if (current) clearDraft();
            showError (current ? "Saved " + folder.getFullPathName() : "Saved snapshot. New edits still need saving.");
            stemsRefused = ! startStems (stems, folder);
            finished (current);
        });
    };
    const auto saveTo = [this, finished, write] (const juce::File& folder)
    {
        whenEditsAreIn ([finished, write, folder] (bool go)
        {
            if (go) write (folder);
            else finished (false);
        });
    };
    if (! saveAs && ! project.saveAsCopy && project.folder != juce::File())
        return saveTo (project.folder);

    naming = true;
    const auto root = projectsRoot();
    auto* dialog = new juce::AlertWindow ("Save project", "Project folder inside " + root.getFullPathName(),
                                          juce::MessageBoxIconType::NoIcon, this);
    dialog->addTextEditor ("name", suggestedProjectName (root, juce::Time::getCurrentTime()), "Name");
    dialog->addButton ("Save", 1, juce::KeyPress (juce::KeyPress::returnKey));
    dialog->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    dialog->enterModalState (true, juce::ModalCallbackFunction::create (
        [safe = juce::Component::SafePointer<MainComponent> (this), dialog, root, saveTo, finished] (int result)
    {
        if (! safe) return;
        safe->naming = false;
        if (result != 1) { finished (false); return; }
        const auto name = dialog->getTextEditorContents ("name").trim();
        if (name.isEmpty() || name.endsWithChar ('.') || name.containsAnyOf ("/\\:") || name != juce::File::createLegalFileName (name))
        {
            safe->showError ("Use a valid project name without a path");
            finished (false);
            return;
        }
        const auto folder = root.getChildFile (name);
        if (folder.exists() || folder.isSymbolicLink() || folder.getParentDirectory() != root)
        {
            safe->showError ("Choose a new project name. Existing folders are protected.");
            finished (false);
            return;
        }
        saveTo (folder);
    }), true);
}

//==============================================================================
//==============================================================================
uint64_t MainComponent::clipFingerprint() const
{
    // Include mixer changes from MIDI and pedals that bypass editor callbacks. Nothing here may
    // depend on which scene is active: launching a scene edits nothing (the click's per-scene mutes
    // stand for the click with a click track).
    const auto& ts = engine.transport();
    uint64_t h = (uint64_t) juce::roundToInt (ts.bpm.load() * 100.0);
    const auto mix = [&h] (float v) { h = (h ^ (uint64_t) juce::roundToInt (v * 100000.0f)) * 1099511628211ull; };
    mix (engine.getMasterVolume());
    mix (ts.feedback.load());
    mix (ts.metronomeLevel.load());
    if (const auto& click = engine.clickTrack(); click.exists.load())
    {
        mix (1.0f + click.pan.load());
        mix (click.solo.load() ? 1.0f : 0.0f);
        mix (click.songMute.load() ? 1.0f : 0.0f);
        mix (click.songOff.load() ? 1.0f : 0.0f);
        for (const auto& mute : click.mutes)
            mix (mute.load() ? 1.0f : 0.0f);
    }
    mix (ts.metronomeAccentDb.load());
    mix (ts.metronomeSubdivisionDb.load());
    for (const auto& beat : ts.metronomeBeats)
        h = (h ^ (uint64_t) beat.load()) * 1099511628211ull;
    h = (h ^ faderFingerprint (engine)) * 1099511628211ull;
    for (int t = 0; t < ts.numTracks.load(); ++t)
    {
        mix (engine.trackParams (t).solo.load() ? 1.0f : 0.0f);
    }
    for (int scene = 0; scene < ts.numScenes.load(); ++scene)
        h = (h ^ engine.sceneMuteMask (scene)) * 1099511628211ull;
    for (int value : { (int) ts.numerator.load(), (int) ts.denominator.load(), (int) ts.quantize.load(),
                       (int) ts.mode.load(), (int) ts.countInBars.load(), (int) ts.freeBars.load(),
                       (int) ts.metronomeSubdivision.load(), (int) ts.metronomeSound.load(), (int) ts.metronomeTiming.load(),
                       (int) (! engine.clickTrack().exists.load() && ts.metronomeOn.load()), (int) ts.numTracks.load(), (int) ts.unusedTracks.load(), (int) ts.numScenes.load() })
        h = (h ^ (uint64_t) value) * 1099511628211ull;
    for (int t = 0; t < kMaxTracks; ++t)
        for (int s = 0; s < kMaxScenes; ++s)
        {
            const auto& slot = engine.slotStatus (t, s);
            if (slot.getState() == ClipState::Empty)
                continue;
            for (const uint64_t v : { (uint64_t) (t * kMaxScenes + s + 1), (uint64_t) slot.contentVersion.load(),
                                      (uint64_t) slot.layerCount.load(), (uint64_t) slot.length.load() })
                h = (h ^ v) * 1099511628211ull;
        }
    return h;
}

update::SessionState MainComponent::updateSession() const
{
    const auto& ts = engine.transport();
    update::SessionState state;
    const auto take = engine.songRecordStatus();
    state.transportRunning = ts.running.load() || ts.stopping.load() || engine.song().isPlaying();
    state.recording = ts.countingIn.load() || take.active || take.requested;
    bool anyClip = false;
    for (int t = 0; t < kMaxTracks; ++t)
        for (int s = 0; s < kMaxScenes; ++s)
        {
            const auto& slot = engine.slotStatus (t, s);
            const auto clip = slot.getState();
            if (clip == ClipState::ArmedRecord || clip == ClipState::Recording || clip == ClipState::Overdubbing
                || slot.capturing.load())
                state.recording = true;
            if (clip == ClipState::Playing)
                state.transportRunning = true;
            anyClip = anyClip || clip != ClipState::Empty;
        }
    state.exporting = exporter != nullptr;
    state.unsaved = mixerEdited || midiEditPending() || (anyClip && project.folder == juce::File()) || clipFingerprint() != savedClipFingerprint;
    return state;
}

//==============================================================================
void MainComponent::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
}

void MainComponent::loopDragBegin (const juce::Image& image)
{
    const auto scale = juce::jmax (1.0f, juce::Component::getApproximateScaleFactorForComponent (&grid));
    dragGhost.image = image;
    dragGhost.setSize (juce::roundToInt ((float) image.getWidth() / scale), juce::roundToInt ((float) image.getHeight() / scale));
    dragGhost.setVisible (true);
    dragGhost.toFront (false);
}

bool MainComponent::loopDragMove (const juce::var& what, juce::Point<int> screenPos)
{
    const auto local = getLocalPoint (nullptr, screenPos);
    dragGhost.setCentrePosition (local);
    dragGhost.toFront (false);
    return songView.loopDragOver (what, screenPos);
}

void MainComponent::loopDragEnd (const juce::var& what, juce::Point<int> screenPos, bool drop)
{
    dragGhost.setVisible (false);
    dragGhost.image = {};
    if (drop)
        songView.loopDrop (what, screenPos);
    else
        songView.loopDragExit();
}

void MainComponent::layoutGrid()
{
    gridTracks = engine.trackSlots();
    gridScenes = engine.transport().numScenes.load();
    const auto bar = gridViewport.getScrollBarThickness();
    auto minimum = GridComponent::minimumContentSize (gridTracks.number(), gridScenes);
    minimum.y += grid.expandedHeight();   // the members of expanded loop stacks
    auto width = gridViewport.getWidth();
    auto height = gridViewport.getHeight();
    if (minimum.x > width || (minimum.y > height && minimum.x > width - bar)) height -= bar;
    if (minimum.y > height) width -= bar;
    grid.setSize (juce::jmax (minimum.x, width), juce::jmax (minimum.y, height));
}

int MainComponent::rackHeight() const
{
    return panes.getLayout().preset() == PanePreset::Perform
             ? juce::jlimit (132, 154, (getHeight() - TransportBar::kHeight) / 6) : 0;
}

int MainComponent::footerHeight() const
{
    const auto& layout = panes.getLayout();
    if (footerBoardHidden (settings.footerBoard, layout))
        return 0;
    const int rack = rackHeight();
    const int available = getHeight() - TransportBar::kHeight - rack;
    // Standing rule: mode changes never move or resize the Perform switch tiles.
    const int strip = rack > 0 ? juce::jlimit (kSmallestFooter, 382, available * 45 / 100)
                               : juce::jlimit (kSmallestFooter, 330, available * footerPercent (layout) / 100);
    // Leave space for the Loops title, viewport margins and scrollbar around an open drawer.
    if (rack > 0 && settings.footerBoard == FooterBoard::Auto && grid.expandedHeight() > 0
        && available - strip < grid.expandedHeight() + 60)
        return 0;
    return strip;
}

void MainComponent::layoutToast()
{
    // centred under the top bar, over the views; clicks go through
    const auto width = juce::jlimit (240, juce::jmax (240, getWidth() - 80),
                                     juce::GlyphArrangement::getStringWidthInt (toast.getFont(), toast.getText()) + 48);
    toast.setBounds (juce::Rectangle<int> (width, 40).withCentre ({ getWidth() / 2, transportBar.getBottom() + 30 }));
    toast.toFront (false);
}

void MainComponent::resized()
{
    auto r = getLocalBounds();
    transportBar.setBounds (r.removeFromTop (TransportBar::kHeight));
    // the board strip is the instructions: big enough to read from the floor
    // (with several views up it keeps its readable minimum, so the views get the room;
    // hidden in Arrange and beside the Pedalboard when the footer is automatic)
    const int rack = rackHeight(), strip = footerHeight();
    // Both Perform surfaces use the Pedalboard rack and the same page geometry.
    const bool pedals = rack > 0 && strip > 0 && engine.fbv().mode() == BoardMode::Pedalboard;
    if (pedals)
        performPedals.setBounds (r.removeFromBottom (rack + strip));
    performPedals.setVisible (pedals);
    performRack.setVisible (rack > 0 && ! pedals);
    const int total = rack + strip;
    const bool shared = rack > 0 && strip > 0;
    const auto layout = PedalboardLayout::compute (getWidth(), total);
    const int rackSpace = shared ? total - layout.strip.y : rack;
    if (performRack.isVisible())
    {
        const auto area = r.removeFromBottom (rackSpace);
        performRack.setBounds (shared ? juce::Rectangle<int> (layout.stripHeading.x, area.getY(),
                                                             layout.stripHeading.w + layout.strip.w, layout.strip.h)
                                     : area.reduced (8, 4));
        performRack.refresh();
    }
    boardStrip.setVisible (strip > 0 && ! pedals);
    if (boardStrip.isVisible())
    {
        boardStrip.setPerformHeight (shared ? total : 0);
        boardStrip.setBounds (r.removeFromBottom (total - rackSpace));
    }
    panes.setBounds (r);   // Looper / Keys / Pedalboard, as many as are up
    board.setBounds (getLocalBounds());
    tuner.setBounds (getLocalBounds());
    if (updates != nullptr)
    {
        // small and out of the way: the top-right corner under the transport bar
        auto& badge = updates->badge();
        const auto width = juce::jlimit (150, 360, juce::GlyphArrangement::getStringWidthInt (uiFont (Type::body),
                                                                                           badge.getButtonText()) + 28);
        badge.setBounds (getWidth() - width - 12, TransportBar::kHeight + 4, width, 24);
        panes.setTopRightCover (badge.isVisible() ? width + 16 : 0);
    }
    if (toast.isVisible())
        layoutToast();
}
} // namespace lm
