#pragma once

#include "../engine/Engine.h"
#include "../midi/MidiInputRouter.h"

#include <juce_audio_utils/juce_audio_utils.h>

namespace lm
{
/** Audio device chooser (ASIO / WASAPI / CoreAudio / ALSA / JACK) + MIDI inputs, latency
    read-out, calibration offset and engine options. */
class SettingsPanel : public juce::Component,
                      private juce::Timer
{
public:
    SettingsPanel (juce::AudioDeviceManager& dm, Engine& e, MidiInputRouter& router);
    ~SettingsPanel() override;

    void resized() override;
    void paint (juce::Graphics&) override;

    std::function<void (double calibrationMs)> onCalibrationChanged;
    std::function<void (double seconds)> onMaxClipSecondsChanged;
    std::function<void (double feedback)> onFeedbackChanged;
    std::function<void (int metronomeOutput)> onMetronomeOutputChanged;

    static juce::String latencySummary (juce::AudioDeviceManager& dm, const Engine& e);

private:
    void timerCallback() override;
    void rebuildMetronomeOutputs();

    juce::AudioDeviceManager& deviceManager;
    Engine& engine;
    MidiInputRouter& midiRouter;

    juce::AudioDeviceSelectorComponent selector;
    juce::Label latencyLabel, midiStatus, hint;
    juce::Label calibrationLabel { {}, "Calibration offset (ms)" }, feedbackLabel { {}, "Overdub feedback" },
                maxClipLabel { {}, "Max loop length (s)" }, metronomeOutLabel { {}, "Metronome output" };
    juce::Slider calibration { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider feedback { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider maxClip { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::ComboBox metronomeOut;
    juce::StringArray lastOutputs;
};
} // namespace lm
