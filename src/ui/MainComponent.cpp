#include "MainComponent.h"
#include "MidiLearnPanel.h"
#include "SettingsPanel.h"

namespace lm
{
MainComponent::MainComponent()
{
    juce::LookAndFeel::setDefaultLookAndFeel (&lookAndFeel);
    setWantsKeyboardFocus (true);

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
        c.type = Command::Type::SetMetronomeOutput;
        c.i64 = settings.metronomeOutput;
        engine.post (c);
    }

    transportBar.onNew = [this] { newProject(); };
    transportBar.onOpen = [this] { openProject(); };
    transportBar.onSave = [this] { saveProject (false); };
    transportBar.onSettings = [this] { showSettings(); };
    transportBar.onMidi = [this] { showMidiPanel(); };
    transportBar.onInputMonitorLevelChanged = [this] (float v) { settings.inputMonitorLevel = v; };
    addAndMakeVisible (transportBar);

    grid.onError = [this] (const juce::String& m) { showError (m); };
    addAndMakeVisible (grid);

    initialiseAudio();

    midiRouter.onWantedChanged = [this] { saveSettings(); };
    midiRouter.start (settings.wantedMidiInputs, ! hadSettings);

    setSize (1440, 900);
    startTimerHz (30);
}

MainComponent::~MainComponent()
{
    stopTimer();
    saveSettings();
    if (settingsWindow != nullptr) delete settingsWindow.getComponent();
    if (midiWindow != nullptr) delete midiWindow.getComponent();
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

    const auto error = deviceManager.initialise (8, 8, saved.get(), true);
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

    // small buffers by default (64-128 samples)
    if (auto* device = deviceManager.getCurrentAudioDevice())
    {
        auto setup = deviceManager.getAudioDeviceSetup();
        int best = 0;
        for (auto size : device->getAvailableBufferSizes())
            if (size >= 64 && size <= 128)
                best = size;   // largest of the low-latency sizes = 128 when available
        if (best > 0 && setup.bufferSize != best)
        {
            setup.bufferSize = best;
            deviceManager.setAudioDeviceSetup (setup, true);
        }
    }
}

void MainComponent::updateChannelNames()
{
    juce::StringArray ins, outs;
    if (auto* d = deviceManager.getCurrentAudioDevice())
    {
        ins = d->getInputChannelNames();
        outs = d->getOutputChannelNames();
        const auto activeIn = d->getActiveInputChannels();
        for (int i = 0; i < ins.size(); ++i)
            if (! activeIn[i])
                ins.set (i, ins[i] + " (off)");
    }
    grid.setChannelNames (ins, outs);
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
    return d->getName() + "  " + juce::String (d->getCurrentBufferSizeSamples()) + " @ "
           + juce::String (sr / 1000.0, 1) + " kHz  round trip " + juce::String (rt, 1) + " ms";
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

    transportBar.refresh (deviceManager.getCpuUsage(), latencyText, midiRouter.getSummary(),
                          ! midiRouter.isAnyWantedDisconnected() && ! midiRouter.getWantedNames().isEmpty());
    grid.refresh();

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
    panel->onMetronomeOutputChanged = [this] (int out)
    {
        Command c;
        c.type = Command::Type::SetMetronomeOutput;
        c.i64 = out;
        engine.post (c);
        settings.metronomeOutput = out;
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

juce::Image MainComponent::snapshotPanel (const juce::String& which)
{
    std::unique_ptr<juce::Component> panel;
    if (which == "midi")
        panel = std::make_unique<MidiLearnPanel> (engine);
    else
        panel = std::make_unique<SettingsPanel> (deviceManager, engine, midiRouter);
    panel->setSize (which == "midi" ? 1180 : 860, which == "midi" ? 760 : 820);
    return panel->createComponentSnapshot (panel->getLocalBounds());
}

void MainComponent::saveSettings()
{
    if (auto xml = deviceManager.createStateXml())
        settings.audioDeviceState = xml->toString();
    settings.midiMappings = engine.mapping().toVar();
    settings.wantedMidiInputs = midiRouter.getWantedNames();
    settings.calibrationMs = engine.transport().calibrationMs.load();
    settings.feedback = engine.transport().feedback.load();
    settings.inputMonitorLevel = engine.getInputMonitorLevel();
    settings.metronomeOutput = engine.transport().metronomeOutput.load();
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
        c.track = 4;
        c.scene = 8;
        engine.post (c);
        project = ProjectInfo();
    };

    bool anyClip = false;
    for (int t = 0; t < kMaxTracks; ++t)
        for (int s = 0; s < kMaxScenes; ++s)
            anyClip = anyClip || engine.slotStatus (t, s).getState() != ClipState::Empty;

    if (! anyClip)
    {
        reset();
        return;
    }

    juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon, "New project",
                                        "Discard all clips in the current project?", "Discard", "Cancel", this,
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
            showError ("Opened " + f.getParentDirectory().getFileName());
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
            showError ("Saved " + project.folder.getFullPathName());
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
        showError ("Saved " + folder.getFullPathName());
        saveSettings();
    });
}

//==============================================================================
void MainComponent::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
}

void MainComponent::resized()
{
    auto r = getLocalBounds();
    transportBar.setBounds (r.removeFromTop (100));
    grid.setBounds (r.reduced (6));
}
} // namespace lm
