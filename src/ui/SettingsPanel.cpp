#include "SettingsPanel.h"
#include "LoopMindLookAndFeel.h"

namespace lm
{
SettingsPanel::SettingsPanel (juce::AudioDeviceManager& dm, Engine& e, MidiInputRouter& router)
    : deviceManager (dm), engine (e), midiRouter (router),
      selector (dm, 0, 32, 0, 32, true, false, false, false)
{
    addAndMakeVisible (selector);

    latencyLabel.setFont (juce::Font (juce::FontOptions (17.0f, juce::Font::bold)));
    latencyLabel.setColour (juce::Label::textColourId, Palette::selected);
    addAndMakeVisible (latencyLabel);

    midiStatus.setFont (juce::Font (juce::FontOptions (15.0f)));
    midiStatus.setJustificationType (juce::Justification::topLeft);
    addAndMakeVisible (midiStatus);

    hint.setFont (juce::Font (juce::FontOptions (14.0f)));
    hint.setColour (juce::Label::textColourId, Palette::textDim);
    hint.setJustificationType (juce::Justification::topLeft);
    hint.setText ("Small buffers (64-128 samples) give the tightest feel. Software monitoring is on by default "
                  "(the guitar is heard through the track FX), so turn the interface's hardware Direct Monitor off "
                  "(Focusrite Control). Calibration: positive values move recordings earlier (use it if overdubs "
                  "land late), negative values later. MIDI inputs ticked above are reopened automatically after "
                  "sleep or replug.",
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

    metronomeOut.onChange = [this]
    {
        if (metronomeOut.getSelectedId() > 0 && onMetronomeOutputChanged)
            onMetronomeOutputChanged ((metronomeOut.getSelectedId() - 1) * 2);
    };

    for (juce::Component* c : std::initializer_list<juce::Component*> { &calibrationLabel, &calibration, &feedbackLabel, &feedback,
                                                                       &maxClipLabel, &maxClip, &metronomeOutLabel, &metronomeOut })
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

    const auto in = d->getInputLatencyInSamples();
    const auto out = d->getOutputLatencyInSamples();
    const auto buf = d->getCurrentBufferSizeSamples();
    auto ms = [sr] (double samples) { return juce::String (samples * 1000.0 / sr, 1) + " ms"; };
    return dm.getCurrentAudioDeviceType() + "  " + juce::String (sr / 1000.0, 1) + " kHz  buffer " + juce::String (buf)
           + "  |  round trip " + ms (in + out) + " (in " + ms (in) + ", out " + ms (out) + ")"
           + "  |  record shift " + ms ((double) e.transport().latencySamples.load());
}

void SettingsPanel::rebuildMetronomeOutputs()
{
    juce::StringArray outs;
    if (auto* d = deviceManager.getCurrentAudioDevice())
        outs = d->getOutputChannelNames();
    if (outs == lastOutputs && metronomeOut.getNumItems() > 0)
        return;
    lastOutputs = outs;

    metronomeOut.clear (juce::dontSendNotification);
    for (int i = 0; i + 1 < juce::jmax (2, outs.size()); i += 2)
        metronomeOut.addItem ("Out " + juce::String (i + 1) + "/" + juce::String (i + 2), i / 2 + 1);
    metronomeOut.setSelectedId (engine.transport().metronomeOutput.load() / 2 + 1, juce::dontSendNotification);
}

void SettingsPanel::timerCallback()
{
    latencyLabel.setText (latencySummary (deviceManager, engine), juce::dontSendNotification);
    rebuildMetronomeOutputs();

    juce::String s = "MIDI inputs: ";
    const auto status = midiRouter.getStatus();
    if (status.empty())
        s << "none enabled";
    for (const auto& d : status)
        s << "\n  " << d.name << ": " << (d.present ? (d.enabled ? "connected" : "reopening...") : "disconnected (waiting for it to return)");
    midiStatus.setText (s, juce::dontSendNotification);
}

void SettingsPanel::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
}

void SettingsPanel::resized()
{
    auto r = getLocalBounds().reduced (12);
    auto bottom = r.removeFromBottom (250);
    selector.setBounds (r);

    latencyLabel.setBounds (bottom.removeFromTop (28));
    auto row = [&bottom] (juce::Label& l, juce::Component& c)
    {
        auto line = bottom.removeFromTop (30);
        l.setBounds (line.removeFromLeft (190));
        c.setBounds (line.removeFromLeft (juce::jmin (420, line.getWidth())).reduced (0, 2));
    };
    row (calibrationLabel, calibration);
    row (feedbackLabel, feedback);
    row (maxClipLabel, maxClip);
    row (metronomeOutLabel, metronomeOut);
    auto rest = bottom.reduced (0, 4);
    midiStatus.setBounds (rest.removeFromLeft (rest.getWidth() / 2));
    hint.setBounds (rest);
}
} // namespace lm
