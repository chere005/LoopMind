#include "SettingsPanel.h"
#include "LoopMindLookAndFeel.h"
#include "../audio/AudioSetup.h"

namespace lm
{
SettingsPanel::SettingsPanel (juce::AudioDeviceManager& dm, Engine& e, MidiInputRouter& router)
    : deviceManager (dm), engine (e), midiRouter (router),
      selector (dm, 0, kMaxDeviceChannels, 0, kMaxDeviceChannels, false, false, false, false)
{
    addAndMakeVisible (selector);

    latencyLabel.setFont (uiFont (Type::label, true));
    latencyLabel.setColour (juce::Label::textColourId, Palette::selected);
    latencyLabel.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (latencyLabel);

    routeLabel.setFont (uiFont (Type::body));
    routeLabel.setColour (juce::Label::textColourId, Palette::textDim);
    routeLabel.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (routeLabel);

    profileStatus.setFont (uiFont (Type::body));
    profileStatus.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (profileStatus);
    lowLatency.setTooltip ("Use the same interface for input and output, enable all its inputs, and select a small buffer");
    lowLatency.onClick = [this] { applyLowLatency(); };
    addAndMakeVisible (lowLatency);

    midiStatus.setFont (uiFont (Type::body));
    midiStatus.setJustificationType (juce::Justification::topLeft);
    addAndMakeVisible (midiStatus);

    hint.setFont (uiFont (Type::body));
    hint.setColour (juce::Label::textColourId, Palette::textDim);
    hint.setJustificationType (juce::Justification::topLeft);
    hint.setText ("For software monitoring through the track FX, turn off hardware Direct Monitor on the interface. "
                  "A positive calibration offset moves recordings earlier. Enabled MIDI inputs reopen automatically "
                  "after sleep or replug.",
                  juce::dontSendNotification);
    addAndMakeVisible (hint);

    calibration.setRange (-50.0, 50.0, 0.1);
    calibration.setValue (engine.transport().calibrationMs.load(), juce::dontSendNotification);
    calibration.onValueChange = [this] { if (onCalibrationChanged) onCalibrationChanged (calibration.getValue()); };

    feedback.setRange (0.0, 1.0, 0.01);
    feedback.setValue (engine.transport().feedback.load(), juce::dontSendNotification);
    feedback.onValueChange = [this] { if (onFeedbackChanged) onFeedbackChanged (feedback.getValue()); };

    maxClip.setRange (10.0, 600.0, 1.0);
    maxClip.setValue (engine.getMaxClipSeconds(), juce::dontSendNotification);
    maxClip.setTooltip ("Memory preallocated per recording slot (applies to the next recordings)");
    // apply once the drag ends: each change reallocates the record pool
    maxClip.onValueChange = [this] { if (! maxClip.isMouseButtonDown() && onMaxClipSecondsChanged) onMaxClipSecondsChanged (maxClip.getValue()); };
    maxClip.onDragEnd = [this] { if (onMaxClipSecondsChanged) onMaxClipSecondsChanged (maxClip.getValue()); };

    // a track press's mute / unmute (press mode MUTE): at once or on the grid
    muteTiming.addItem ("Instant", 1);
    muteTiming.addItem ("Next beat", 2);
    muteTiming.addItem ("Next bar", 3);
    muteTiming.setSelectedId ((int) engine.muteTiming() + 1, juce::dontSendNotification);
    muteTiming.setTooltip ("When a track press mutes or unmutes its loop: at once, or on the next beat / bar (the loop keeps running in phase either way)");
    muteTiming.onChange = [this]
    {
        const auto timing = (MuteTiming) juce::jlimit (0, 2, muteTiming.getSelectedId() - 1);
        engine.setMuteTiming (timing);
        if (onMuteTimingChanged) onMuteTimingChanged (timing);
    };

    recordHold.setRange (kMinRecordHoldSeconds, kMaxRecordHoldSeconds, 0.1);
    recordHold.setValue (engine.recordHoldSeconds(), juce::dontSendNotification);
    recordHold.setTooltip ("After a press that starts a recording, holding the switch this long undoes the take. Other holds stay at 0.6 s");
    // the engine follows the drag; the settings are saved once it ends
    recordHold.onValueChange = [this]
    {
        engine.setRecordHoldSeconds (recordHold.getValue());
        if (! recordHold.isMouseButtonDown() && onRecordHoldChanged) onRecordHoldChanged (engine.recordHoldSeconds());
    };
    recordHold.onDragEnd = [this] { if (onRecordHoldChanged) onRecordHoldChanged (engine.recordHoldSeconds()); };

    sceneSwitch.addItem ("At the end of the loop", 1);
    sceneSwitch.addItem ("Immediately", 2);
    sceneSwitch.setSelectedId ((int) engine.sceneSwitch() + 1, juce::dontSendNotification);
    sceneSwitch.setTooltip ("When launching another scene takes over: after the playing scene finishes its loop, or at once on the press");
    sceneSwitch.onChange = [this]
    {
        const auto value = (SceneSwitch) juce::jlimit (0, 1, sceneSwitch.getSelectedId() - 1);
        engine.setSceneSwitch (value);
        if (onSceneSwitchChanged) onSceneSwitchChanged (value);
    };

    for (juce::Component* c : std::initializer_list<juce::Component*> { &calibrationLabel, &calibration, &feedbackLabel, &feedback,
                                                                       &maxClipLabel, &maxClip, &muteTimingLabel, &muteTiming,
                                                                       &recordHoldLabel, &recordHold,
                                                                       &sceneSwitchLabel, &sceneSwitch })
        addAndMakeVisible (c);

    timerCallback();
    startTimerHz (4);
}

SettingsPanel::~SettingsPanel()
{
    stopTimer();
}

juce::String SettingsPanel::latencySummary (juce::AudioDeviceManager& dm, const Engine& e)
{
    auto* d = dm.getCurrentAudioDevice();
    if (d == nullptr)
        return "No audio device";

    const auto sr = d->getCurrentSampleRate();
    if (sr <= 0)
        return "No audio device";

    const auto buf = d->getCurrentBufferSizeSamples();
    auto ms = [sr] (double samples) { return juce::String (samples * 1000.0 / sr, 1) + " ms"; };
    const auto trip = audio::driverRoundTripMs (*d);
    return dm.getCurrentAudioDeviceType() + "  " + juce::String (sr / 1000.0, 1) + " kHz  buffer " + juce::String (buf)
           + (trip ? "  |  driver round trip " + juce::String (*trip, 2) + " ms (in "
                     + ms (d->getInputLatencyInSamples()) + ", out " + ms (d->getOutputLatencyInSamples()) + ")"
                   : juce::String ("  |  driver latency unavailable"))
           + "  |  record shift " + ms ((double) e.transport().latencySamples.load());
}

bool SettingsPanel::transportInUse() const noexcept
{
    const auto& transport = engine.transport();
    if (transport.running.load() || transport.stopping.load())
        return true;
    const int tracks = transport.numTracks.load();
    const int scenes = transport.numScenes.load();
    for (int track = 0; track < tracks; ++track)
        for (int scene = 0; scene < scenes; ++scene)
        {
            const auto& slot = engine.slotStatus (track, scene);
            const auto state = slot.getState();
            if (state == ClipState::Recording || state == ClipState::ArmedRecord || state == ClipState::Overdubbing
                 || slot.capturing.load())
                return true;
        }
    return false;
}

void SettingsPanel::applyLowLatency()
{
    if (transportInUse())
        return;

    bool hasClips = false;
    for (int t = 0; t < kMaxTracks; ++t)
        for (int scene = 0; scene < kMaxScenes; ++scene)
            hasClips = hasClips || engine.slotStatus (t, scene).length.load() > 0;

    lastProfileMessage = audio::configureLowLatency (deviceManager, hasClips ? engine.clipRate() : 0.0, false,
                                                     [this] { return ! transportInUse(); }, true);
    lastProfileSetup = deviceManager.getAudioDeviceSetup();
    lastProfileFailed = lastProfileMessage.isNotEmpty();
    if (! lastProfileFailed)
    {
        auto* current = deviceManager.getCurrentAudioDevice();
        const auto roundTrip = current != nullptr ? audio::driverRoundTripMs (*current) : std::nullopt;
        if (audio::usesSplitDevices (deviceManager))
            lastProfileMessage = "Buffer set. Choose one interface for both directions to remove split-device latency.";
        else if (roundTrip && *roundTrip >= 5.0)
            lastProfileMessage = "All inputs enabled. Driver round trip is " + juce::String (*roundTrip, 1) + " ms.";
        else
            lastProfileMessage = "Paired input and output. All inputs enabled.";
    }
    timerCallback();
}

void SettingsPanel::timerCallback()
{
    latencyLabel.setText (latencySummary (deviceManager, engine), juce::dontSendNotification);
    const auto setup = deviceManager.getAudioDeviceSetup();
    if (lastProfileSetup && *lastProfileSetup != setup)
    {
        lastProfileMessage.clear();
        lastProfileFailed = false;
        lastProfileSetup.reset();
    }
    auto input = setup.inputDeviceName.isNotEmpty() ? setup.inputDeviceName : juce::String ("None");
    const auto output = setup.outputDeviceName.isNotEmpty() ? setup.outputDeviceName : juce::String ("None");
    if (auto* device = deviceManager.getCurrentAudioDevice(); device != nullptr && setup.inputDeviceName.isNotEmpty())
    {
        const auto active = device->getActiveInputChannels().countNumberOfSetBits();
        const auto available = device->getInputChannelNames().size();
        input += " (" + juce::String (active) + "/" + juce::String (available) + " inputs enabled)";
    }
    const auto route = "Input: " + input + "    |    Output: " + output;
    routeLabel.setText (route, juce::dontSendNotification);
    routeLabel.setTooltip (route);

    const auto busy = transportInUse();
    const auto split = audio::usesSplitDevices (deviceManager);
    const auto duplexDevice = split ? audio::recommendedDuplexDevice (deviceManager) : juce::String();
    lowLatency.setButtonText (duplexDevice.isNotEmpty() ? "Use " + duplexDevice : "Use low-latency audio");
    lowLatency.setEnabled (! busy);
    profileStatus.setText (busy ? "Stop the transport to change the audio setup."
                                : (lastProfileMessage.isEmpty() && split
                                      ? juce::String (duplexDevice.isNotEmpty() ? "Pairs input and output and enables every input."
                                                                               : "Separate devices can add monitoring latency.")
                                      : lastProfileMessage),
                           juce::dontSendNotification);
    profileStatus.setColour (juce::Label::textColourId, lastProfileFailed && ! busy ? Palette::overdubbing
                                                                                  : Palette::textDim);

    refreshMidiDevices();
}

void SettingsPanel::refreshMidiDevices()
{
    const auto groups = midiRouter.getDeviceGroups();
    juce::StringArray keys;
    for (const auto& g : groups)
        keys.add (g.key);
    if (keys != midiToggleKeys)
    {
        midiToggles.clear();
        midiToggleKeys = keys;
        for (const auto& g : groups)
        {
            auto* t = midiToggles.add (new juce::ToggleButton());
            const auto key = g.key;
            t->onClick = [this, t, key] { midiRouter.setGroupEnabled (key, t->getToggleState()); };
            t->setTooltip (g.ports.joinIntoString ("\n"));
            addAndMakeVisible (t);
        }
        resized();
    }
    for (size_t i = 0; i < groups.size(); ++i)
    {
        const auto& g = groups[i];
        auto* t = midiToggles[(int) i];
        const auto wanted = g.enabled > 0 || (g.present == 0);
        juce::String text = g.name;
        if (g.ports.size() > 1)
            text << " (" << g.ports.size() << " ports)";
        text << (g.board ? "  -  board: " : "  -  keyboard: ")
             << (g.present == 0 ? "disconnected (waiting for it to return)"
                                : (g.enabled == 0 ? "off" : (g.enabled < g.present ? "reopening..." : "connected")));
        t->setButtonText (text);
        t->setToggleState (wanted, juce::dontSendNotification);
    }
    midiStatus.setText (groups.empty() ? "MIDI devices: none found" : "MIDI devices (new ones are enabled when plugged in):",
                        juce::dontSendNotification);
}

void SettingsPanel::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
}

void SettingsPanel::resized()
{
    auto r = getLocalBounds().reduced (12);
    auto header = r.removeFromTop (81);
    latencyLabel.setBounds (header.removeFromTop (26));
    routeLabel.setBounds (header.removeFromTop (22));
    auto actionRow = header.removeFromTop (32);
    lowLatency.setBounds (actionRow.removeFromLeft (juce::jmin (300, actionRow.getWidth() / 2)));
    actionRow.removeFromLeft (10);
    profileStatus.setBounds (actionRow);
    r.removeFromTop (6);

    auto bottom = r.removeFromBottom (312);
    selector.setBounds (r);
    auto row = [&bottom] (juce::Label& l, juce::Component& c)
    {
        auto line = bottom.removeFromTop (30);
        l.setBounds (line.removeFromLeft (190));
        c.setBounds (line.removeFromLeft (juce::jmin (420, line.getWidth())).reduced (0, 2));
    };
    row (calibrationLabel, calibration);
    row (feedbackLabel, feedback);
    row (maxClipLabel, maxClip);
    row (muteTimingLabel, muteTiming);
    row (recordHoldLabel, recordHold);
    row (sceneSwitchLabel, sceneSwitch);
    auto rest = bottom.reduced (0, 4);
    auto midi = rest.removeFromLeft (rest.getWidth() / 2);
    midiStatus.setBounds (midi.removeFromTop (24));
    for (auto* t : midiToggles)
        t->setBounds (midi.removeFromTop (26));
    hint.setBounds (rest);
}
} // namespace lm
