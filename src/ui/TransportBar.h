#pragma once

#include "../engine/Engine.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
/** Play/stop, tempo, time signature, metronome, count-in, quantize, free/tempo mode,
    CPU / latency / MIDI read-outs and the project / settings buttons. */
class TransportBar : public juce::Component
{
public:
    explicit TransportBar (Engine& e);

    /** Pull engine state (tempo derived in free mode, tap tempo, footswitch toggles...). */
    void refresh (double cpuUsage, const juce::String& latencyText, const juce::String& midiText, bool midiOk);

    void paint (juce::Graphics&) override;
    void resized() override;

    std::function<void()> onNew, onOpen, onSave, onSettings, onMidi;
    std::function<void (float)> onInputMonitorLevelChanged;   // persist

private:
    void post (Command::Type type, int64_t i64 = 0, double value = 0.0, int channels = 1);

    Engine& engine;
    juce::TextButton play { "PLAY" }, tap { "TAP" }, metronome { "CLICK" };
    juce::Slider tempo { juce::Slider::IncDecButtons, juce::Slider::TextBoxLeft };
    juce::Slider metronomeLevel { juce::Slider::LinearHorizontal, juce::Slider::NoTextBox };
    juce::Slider inputMonitor { juce::Slider::LinearHorizontal, juce::Slider::NoTextBox };
    juce::Label inputMonitorLabel { {}, "LIVE IN" };
    juce::ComboBox timeSig, countIn, quantize, mode, freeBars;
    juce::Label position, cpu, latency, midi, expression;
    juce::TextButton newButton { "New" }, openButton { "Open" }, saveButton { "Save" },
                     settingsButton { "Audio / Settings" }, midiButton { "MIDI / FBV" };
};
} // namespace lm
