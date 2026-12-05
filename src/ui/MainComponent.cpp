#include "MainComponent.h"
#include "MidiLearnPanel.h"
#include "MetronomePanel.h"
#include "MixerPanel.h"
#include "LoopMindAssets.h"
#include "SettingsPanel.h"
#include "../audio/AudioSetup.h"

namespace lm
{
namespace
{
class AboutPanel : public juce::Component
{
public:
    AboutPanel()
    {
        mark = juce::Drawable::createFromImageData (LoopMindAssets::logo_svg, LoopMindAssets::logo_svgSize);
        licenses.setMultiLine (true);
        licenses.setReadOnly (true);
        licenses.setFont (uiFont (15.0f));
        licenses.setText (juce::String::fromUTF8 (LoopMindAssets::ThirdPartyNotices_txt,
                                                 LoopMindAssets::ThirdPartyNotices_txtSize), false);
        addAndMakeVisible (licenses);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (Palette::background);
        auto heading = getLocalBounds().reduced (20, 12).removeFromTop (60);
        if (mark != nullptr)
            mark->drawWithin (g, heading.removeFromLeft (72).reduced (4).toFloat(), juce::RectanglePlacement::centred, 1.0f);
        heading.removeFromLeft (7);
        g.setColour (Palette::text);
        g.setFont (uiFont (25.0f, true));
        g.drawText ("LoopMind", heading.removeFromTop (33), juce::Justification::centredLeft);
        g.setColour (Palette::textDim);
        g.setFont (monoFont (13.0f));
        g.drawText (JUCE_APPLICATION_VERSION_STRING, heading, juce::Justification::centredLeft);
        g.setFont (uiFont (14.0f, true));
        g.drawText ("Third-party notices", 20, 83, getWidth() - 40, 24, juce::Justification::centredLeft);
    }

    void resized() override { licenses.setBounds (getLocalBounds().reduced (20).withTrimmedTop (90)); }

private:
    std::unique_ptr<juce::Drawable> mark;
    juce::TextEditor licenses;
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
    {
        Command c;
        c.type = Command::Type::SetCalibration;
        c.value = settings.calibrationMs;
        engine.post (c);
        c.type = Command::Type::SetFeedback;
        c.value = settings.feedback;
        engine.post (c);
        c.type = Command::Type::SetMode;
        c.i64 = (int) LoopMode::Tempo;
        engine.post (c);
    }

    transportBar.onNew = [this] { newProject(); };
    transportBar.onOpen = [this] { openProject(); };
    transportBar.onSave = [this] { saveProject (false); };
    transportBar.onSettings = [this] { showSettings(); };
    transportBar.onMidi = [this] { showMidiPanel(); };
    transportBar.onMixer = [this] { showMixer(); };
    transportBar.onMetronome = [this] { showMetronome(); };
    transportBar.onAbout = [this] { showAbout(); };
    transportBar.onInputMonitorLevelChanged = [this] (float v) { settings.inputMonitorLevel = v; };
    addAndMakeVisible (transportBar);

    grid.onError = [this] (const juce::String& m) { showError (m); };
    grid.onEditTrackFx = [this] (int track) { showMixer (track); };
    grid.onProjectEdited = [this] { mixerEdited = true; };
    gridViewport.setViewedComponent (&grid, false);
    gridViewport.setScrollBarsShown (true, true);
    addAndMakeVisible (gridViewport);
    addAndMakeVisible (inspector);
    inspector.onEdit = [this] { showMixer (engine.transport().selectedTrack.load()); };

    footswitches.onBoard = [this] { toggleBoard(); };
    footswitches.onTuner = [this]
    {
        if (deviceManager.getCurrentAudioDevice() != nullptr)
            postAction (Action::ShowTuner);
        else
            showError ("Choose an audio input in Audio Settings to use the tuner");
    };
    addAndMakeVisible (footswitches);
    board.onClose = [this] { board.setVisible (false); };
    tuner.onClose = [this] { postAction (Action::DismissTuner); };
    addChildComponent (board);
    addChildComponent (tuner);

    if (snapshotMode)
        prepareSnapshotDemo();
    else
    {
        initialiseAudio();
        midiRouter.onWantedChanged = [this] { saveSettings(); };
        midiRouter.start (settings.wantedMidiInputs, ! hadSettings);
    }

    setSize (1440, 900);
    startTimerHz (30);
}

MainComponent::~MainComponent()
{
    stopTimer();
    saveSettings();
    if (settingsWindow != nullptr) delete settingsWindow.getComponent();
    if (midiWindow != nullptr) delete midiWindow.getComponent();
    if (metronomeWindow != nullptr) delete metronomeWindow.getComponent();
    if (mixerWindow != nullptr) delete mixerWindow.getComponent();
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
    deviceManager.addAudioCallback (this);
    updateChannelNames();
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
    applyDeviceMetronomeRoutes();
}

void MainComponent::applyDeviceMetronomeRoutes()
{
    auto* device = deviceManager.getCurrentAudioDevice();
    if (device == nullptr)
        return;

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
    for (int i = 0; i < kMetronomeRouteCount; ++i)
        engine.postMetronomeRoute (i, settings.metronomeRoutes[(size_t) i]);
}

void MainComponent::changeListenerCallback (juce::ChangeBroadcaster*)
{
    updateChannelNames();
    saveSettings();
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
    const auto newRate = device->getCurrentSampleRate();
    bool anyClip = false;
    for (int t = 0; t < kMaxTracks; ++t)
        for (int s = 0; s < kMaxScenes; ++s)
            anyClip = anyClip || engine.slotStatus (t, s).getState() != ClipState::Empty;

    engine.prepare (newRate, device->getCurrentBufferSizeSamples(), (int) ins.size(), (int) outs.size());

    if (anyClip && newRate > 0 && std::abs (newRate - oldRate) > 0.5)
    {
        // clips are in old-rate samples: stop, then resample them on the message thread
        // (timerCallback) once the stop has been applied by the audio thread
        Command stop;
        stop.type = Command::Type::StopAll;
        engine.post (stop);
        if (pendingRateFrom <= 0.0)
            pendingRateFrom = oldRate;
        rateChangeBlock = engine.transport().blocksProcessed.load();
    }
    engine.setChannelMaps (ins, outs);

    Command c;
    c.type = Command::Type::SetDeviceLatency;
    c.i64 = device->getInputLatencyInSamples();
    c.channels = device->getOutputLatencyInSamples();
    engine.post (c);
}

void MainComponent::audioDeviceStopped()
{
    engine.audioStopped();
}

//==============================================================================
juce::String MainComponent::latencyShort() const
{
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
    const auto& ts = engine.transport();
    if (pendingRateFrom <= 0.0 || ts.blocksProcessed.load() - rateChangeBlock < 2 || ts.running.load() || ts.stopping.load())
        return;

    const auto from = pendingRateFrom;
    pendingRateFrom = 0.0;
    juce::String err;
    if (ProjectIO::resampleSession (engine, from, err))
        showError ("Sample rate changed: clips converted from " + juce::String (from / 1000.0, 1) + " to "
                   + juce::String (engine.getSampleRate() / 1000.0, 1) + " kHz");
    else
        showError ("Sample rate change: " + err);
}

void MainComponent::timerCallback()
{
    engine.service();
    convertClipsAfterRateChange();

    juce::String latencyText = latencyShort();
    if (juce::Time::getMillisecondCounterHiRes() < statusUntil)
        latencyText = statusMessage;
    else if (engine.didPoolAllocationFail())
        latencyText = "Not enough memory for record buffers - lower the max loop length in Audio / Settings";
    else if (engine.transport().poolStarved.load())
        latencyText = "Waiting for a free record buffer - the armed slot starts recording as soon as one is ready";

    if (const auto count = engine.fbv().overlayRequests(); count != boardRequests)
    {
        if ((count - boardRequests) % 2 != 0)
            toggleBoard();
        boardRequests = count;
    }
    if (const auto count = engine.fbv().fxRequests(); count != fxRequests)
    {
        showError ("FBV action unavailable for this FX stack");
        latencyText = statusMessage;
        fxRequests = count;
    }
    const bool tunerActive = engine.fbv().tunerActive();
    if (tuner.isVisible() != tunerActive)
    {
        tuner.setVisible (tunerActive);
        if (tunerActive) tuner.toFront (false);
    }

    const auto& input = engine.trackParams (engine.transport().selectedTrack.load()).inputMeter;
    transportBar.refresh (deviceManager.getCpuUsage(), latencyText, midiRouter.getSummary(),
                          ! midiRouter.isAnyWantedDisconnected() && ! midiRouter.getWantedNames().isEmpty(),
                          juce::jmax (input.peakLeft.load(), input.peakRight.load()));
    if (gridTracks != engine.transport().numTracks.load() || gridScenes != engine.transport().numScenes.load())
        layoutGrid();
    grid.refresh();
    inspector.repaint();
    footswitches.repaint();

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

    if (mods.isCommandDown())
    {
        if (code == 'Z' && mods.isShiftDown()) { postAction (Action::Redo); return true; }
        if (code == 'Z') { postAction (Action::Undo); return true; }
        if (code == 'Y') { postAction (Action::Redo); return true; }
        if (code == 'S') { saveProject (mods.isShiftDown()); return true; }
        if (code == 'O') { openProject(); return true; }
        if (code == 'N') { newProject(); return true; }
        if (code == ',') { showSettings(); return true; }
        return false;
    }

    if (code == juce::KeyPress::escapeKey && tuner.isVisible()) { postAction (Action::DismissTuner); return true; }
    if (code == juce::KeyPress::escapeKey && board.isVisible()) { board.setVisible (false); return true; }
    if (code == juce::KeyPress::F9Key) { showMixer(); return true; }
    if (ch == 'X' && ! mods.isAnyModifierKeyDown())
    {
        if (dynamic_cast<juce::TextInputTarget*> (getCurrentlyFocusedComponent()) != nullptr)
            return false;
        showMixer();
        return true;
    }
    if (ch == 'B') { toggleBoard(); return true; }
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
    if (ch == 'M') { postAction (Action::ToggleMetronome); return true; }
    if (ch == 'T') { postAction (Action::TapTempo); return true; }
    if (ch == 'E') { postAction (Action::ToggleExpressionTarget); return true; }
    if (ch == 'P')
    {
        Command c;
        c.type = engine.transport().running.load() ? Command::Type::StopAll : Command::Type::TransportPlay;
        engine.post (c);
        return true;
    }
    if (ch >= '1' && ch <= '8')
    {
        postAction ((Action) ((int) Action::CycleTrack1 + (ch - '1')));
        return true;
    }
    return false;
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
        midiWindow->toFront (true);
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
    panel->onRouteChanged = [this] (int index, MetronomeRoute route)
    {
        settings.setMetronomeRoute (index, route);
        saveSettings();
    };

    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned (panel);
    options.dialogTitle = "LoopMind Metronome";
    options.dialogBackgroundColour = Palette::background;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    metronomeWindow = options.launchAsync();
}

void MainComponent::showMixer (int track)
{
    const auto selected = track >= 0 ? track : engine.transport().selectedTrack.load();
    if (mixerWindow != nullptr)
    {
        if (track >= 0 || ! mixerWindow->isVisible())
            selectMixerTrack (selected);
        mixerWindow->setVisible (true);
        mixerWindow->toFront (true);
        return;
    }

    auto* panel = new MixerPanel (engine, project, deviceManager);
    panel->selectStrip (MixerStripKind::Track, selected);
    panel->onAudioSettings = [this] { showSettings(); };
    panel->onEdited = [this] { mixerEdited = true; };
    panel->onStackChanged = [this] (MixerStripKind kind, int index, int scene)
    {
        project.applyFxStack (engine, kind, index, scene);
        mixerEdited = true;
    };

    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned (panel);
    options.dialogTitle = "LoopMind Mixer";
    options.dialogBackgroundColour = Palette::background;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    mixerWindow = options.create();
    mixerWindow->setVisible (true);
    mixerWindow->toFront (true);
}

void MainComponent::selectMixerTrack (int track)
{
    if (mixerWindow != nullptr)
        static_cast<MixerPanel*> (mixerWindow->getContentComponent())->selectStrip (MixerStripKind::Track, track);
}

void MainComponent::showAbout()
{
    auto* panel = new AboutPanel();
    panel->setSize (520, 380);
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

juce::Image MainComponent::snapshotPanel (const juce::String& which)
{
    if (which == "first-loop")
    {
        Command clear;
        clear.type = Command::Type::ResetAll;
        engine.post (clear);
        clear.type = Command::Type::SetGridSize;
        clear.track = kDefaultTrackCount;
        clear.scene = kDefaultSceneCount;
        engine.post (clear);
        ProjectIO::resetMixer (engine);
        project = ProjectInfo();
        engine.process (nullptr, 0, nullptr, 0, 128);
        timerCallback();
        return createComponentSnapshot (getLocalBounds());
    }
    if (which == "board" || which == "tuner")
    {
        auto& overlay = which == "board" ? static_cast<juce::Component&> (board)
                                         : static_cast<juce::Component&> (tuner);
        overlay.setVisible (true);
        return createComponentSnapshot (getLocalBounds());
    }

    std::unique_ptr<juce::Component> panel;
    if (which == "midi")
        panel = std::make_unique<MidiLearnPanel> (engine);
    else if (which == "mixer")
    {
        auto preview = std::make_unique<MixerPanel> (engine, project, deviceManager);
        juce::BigInteger enabledInputs;
        enabledInputs.setRange (0, 8, true);
        preview->setPreviewChannels ("Scarlett 8i6 USB (rehearsal rack audio interface)",
                                     { "Guitar Hi-Z", "Room microphone", "Bass DI", "Keys left", "Keys right",
                                       "Percussion", "S/PDIF left", "S/PDIF right", "Loopback left", "Loopback right" },
                                     { "Main left", "Main right", "Phones left", "Phones right" }, enabledInputs);
        preview->selectStrip (MixerStripKind::Track, 0);
        panel = std::move (preview);
    }
    else if (which == "metronome")
        panel = std::make_unique<MetronomePanel> (engine, deviceManager);
    else if (which == "about")
    {
        panel = std::make_unique<AboutPanel>();
        panel->setSize (520, 380);
    }
    else
        panel = std::make_unique<SettingsPanel> (deviceManager, engine, midiRouter);
    if (panel->getWidth() == 0)
        panel->setSize (which == "midi" ? 1180 : 860, which == "midi" ? 760 : 820);
    return panel->createComponentSnapshot (panel->getLocalBounds());
}

void MainComponent::prepareSnapshotDemo()
{
    constexpr int demoTracks = 4;
    engine.setMaxClipSeconds (5.0);
    engine.prepare (48000.0, 128, 0, 0);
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

    auto wah = defaultFxSlot (FxType::Wah);
    const auto delay = defaultFxSlot (FxType::Delay);
    FxAutomation capture {};
    capture.count = 2;
    capture.points[0].state.count = 2;
    capture.points[0].state.slots[0] = wah;
    capture.points[0].state.slots[1] = delay;
    capture.points[1] = capture.points[0];
    capture.points[1].sample = 48000;
    capture.points[1].state.slots[0].values[0] = 0.8f;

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
            engine.installClip (track, scene, channels, 1, (int64_t) sample.size(), 0.0, 1 + scene % 3,
                                track == 0 && scene == 0 ? &capture : nullptr);
        }
    project.clipNames[0][0] = "Fingerpicked guitar";
    project.clipNames[1][0] = "Low bass";
    project.clipNames[0][1] = "Long name for the verse guitar take";
    project.trackFx[0] = { defaultFxSlot (FxType::HighPass), defaultFxSlot (FxType::Chorus), defaultFxSlot (FxType::Delay) };
    project.applyFxStack (engine, MixerStripKind::Track, 0);
    project.sceneTrackFx[0][0] = FxStackConfig { wah, delay };
    project.applyFxStack (engine, MixerStripKind::Track, 0, 0);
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
    if (auto xml = deviceManager.createStateXml())
        settings.audioDeviceState = xml->toString();
    settings.midiMappings = engine.mapping().toVar();
    settings.wantedMidiInputs = midiRouter.getWantedNames();
    settings.calibrationMs = engine.transport().calibrationMs.load();
    settings.feedback = engine.transport().feedback.load();
    settings.inputMonitorLevel = engine.getInputMonitorLevel();
    settings.lastProject = project.folder.getFullPathName();
    settings.save();
}

//==============================================================================
void MainComponent::newProject()
{
    auto reset = [this]
    {
        Command c;
        c.type = Command::Type::ResetAll;
        engine.post (c);
        c.type = Command::Type::SetGridSize;
        c.track = kDefaultTrackCount;
        c.scene = kDefaultSceneCount;
        engine.post (c);
        c.type = Command::Type::SetRecordingPreset;
        c.track = (int) LoopMode::Tempo;
        c.scene = 0;
        c.i64 = 4;
        c.channels = 4;
        engine.post (c);
        ProjectIO::resetMixer (engine);
        project = ProjectInfo();
        selectMixerTrack (0);
        mixerEdited = false;
    };

    bool anyClip = false;
    for (int t = 0; t < kMaxTracks; ++t)
        for (int s = 0; s < kMaxScenes; ++s)
            anyClip = anyClip || engine.slotStatus (t, s).getState() != ClipState::Empty;

    if (! anyClip && ! mixerEdited)
    {
        reset();
        return;
    }

    juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon, "New project",
                                        "Discard the current session's loops and mixer settings?", "Discard", "Cancel", this,
                                        juce::ModalCallbackFunction::create ([reset] (int r) { if (r == 1) reset(); }));
}

void MainComponent::openProject()
{
    chooser = std::make_unique<juce::FileChooser> ("Open LoopMind project",
                                                   juce::File::getSpecialLocation (juce::File::userDocumentsDirectory),
                                                   "*.loopmind");
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [this] (const juce::FileChooser& fc)
    {
        const auto f = fc.getResult();
        if (! f.existsAsFile())
            return;
        juce::String err;
        if (! ProjectIO::load (engine, project, f.getParentDirectory(), err))
            showError ("Open: " + err);
        else
        {
            selectMixerTrack (0);
            mixerEdited = false;
            for (int i = 0; i < kMetronomeRouteCount; ++i)
                engine.postMetronomeRoute (i, settings.metronomeRoutes[(size_t) i]);
            showError ("Opened " + f.getParentDirectory().getFileName());
        }
    });
}

void MainComponent::saveProject (bool saveAs)
{
    if (pendingRateFrom > 0.0)
    {
        showError ("Converting clips to the new sample rate - save again in a moment");
        return;
    }

    if (! saveAs && project.folder != juce::File())
    {
        juce::String err;
        if (! ProjectIO::save (engine, project, project.folder, err))
            showError ("Save: " + err);
        else
        {
            mixerEdited = false;
            showError ("Saved " + project.folder.getFullPathName());
        }
        return;
    }

    const auto start = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory)
                           .getChildFile ("LoopMind Projects").getChildFile ("New Project");
    chooser = std::make_unique<juce::FileChooser> ("Save project as (a folder is created)", start, "");
    chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
                          [this] (const juce::FileChooser& fc)
    {
        auto folder = fc.getResult();
        if (folder == juce::File())
            return;
        if (folder.hasFileExtension ("loopmind"))
            folder = folder.getParentDirectory();
        juce::String err;
        if (! ProjectIO::save (engine, project, folder, err))
        {
            showError ("Save: " + err);
            return;
        }
        project.folder = folder;   // clips that failed to load were copied along and stay listed
        mixerEdited = false;
        showError ("Saved " + folder.getFullPathName());
        saveSettings();
    });
}

//==============================================================================
void MainComponent::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
}

void MainComponent::layoutGrid()
{
    gridTracks = engine.transport().numTracks.load();
    gridScenes = engine.transport().numScenes.load();
    const auto bar = gridViewport.getScrollBarThickness();
    const auto minimum = GridComponent::minimumContentSize (gridTracks, gridScenes);
    auto width = gridViewport.getWidth();
    auto height = gridViewport.getHeight();
    if (minimum.x > width || (minimum.y > height && minimum.x > width - bar)) height -= bar;
    if (minimum.y > height) width -= bar;
    grid.setSize (juce::jmax (minimum.x, width), juce::jmax (minimum.y, height));
}

void MainComponent::resized()
{
    auto r = getLocalBounds();
    transportBar.setBounds (r.removeFromTop (96));
    footswitches.setBounds (r.removeFromBottom (62));
    inspector.setVisible (r.getWidth() >= 1250);
    inspector.setBounds (r.removeFromRight (inspector.isVisible() ? 254 : 0));
    gridViewport.setBounds (r.reduced (9, 5));
    layoutGrid();
    board.setBounds (getLocalBounds());
    tuner.setBounds (getLocalBounds());
}
} // namespace lm
