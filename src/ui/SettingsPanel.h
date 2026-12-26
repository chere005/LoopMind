#pragma once

#include "../engine/Engine.h"
#include "../midi/MidiInputRouter.h"

#include <juce_audio_utils/juce_audio_utils.h>
#include <optional>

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
    std::function<void (MuteTiming)> onMuteTimingChanged;
    std::function<void (double seconds)> onRecordHoldChanged;
    std::function<void (SceneSwitch)> onSceneSwitchChanged;

    static juce::String latencySummary (juce::AudioDeviceManager& dm, const Engine& e);

private:
    void timerCallback() override;
    bool transportInUse() const noexcept;
    void applyLowLatency();
    void refreshMidiDevices();

    juce::AudioDeviceManager& deviceManager;
    Engine& engine;
    MidiInputRouter& midiRouter;

    juce::AudioDeviceSelectorComponent selector;
    juce::Label latencyLabel, routeLabel, profileStatus, midiStatus, hint;
    // one toggle per physical MIDI device (its ports grouped: the FBV's four ports are one board)
    juce::OwnedArray<juce::ToggleButton> midiToggles;
    juce::StringArray midiToggleKeys;
    juce::TextButton lowLatency { "Use low-latency audio" };
    juce::String lastProfileMessage;
    std::optional<juce::AudioDeviceManager::AudioDeviceSetup> lastProfileSetup;
    bool lastProfileFailed = false;
    juce::Label calibrationLabel { {}, "Calibration offset (ms)" }, feedbackLabel { {}, "Overdub feedback" },
                maxClipLabel { {}, "Max loop length (s)" }, muteTimingLabel { {}, "Mute/unmute timing" },
                recordHoldLabel { {}, "Record hold to undo (s)" }, sceneSwitchLabel { {}, "Scene switch" };
    juce::ComboBox muteTiming, sceneSwitch;
    juce::Slider calibration { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider feedback { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider maxClip { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider recordHold { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
};
} // namespace lm
