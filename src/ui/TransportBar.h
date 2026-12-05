#pragma once

#include "../engine/Engine.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
class TransportBar : public juce::Component
{
public:
    explicit TransportBar (Engine&);

    void refresh (double cpuUsage, const juce::String& latencyText, const juce::String& midiText,
                  bool midiOk, float inputPeak);
    void paint (juce::Graphics&) override;
    void paintOverChildren (juce::Graphics&) override;
    void resized() override;

    std::function<void()> onNew, onOpen, onSave, onSettings, onMidi, onMixer, onMetronome, onAbout;
    std::function<void (float)> onInputMonitorLevelChanged;

private:
    void post (Command::Type type, int64_t i64 = 0, double value = 0.0);
    void showPresets();
    void applyPreset (int index);

    Engine& engine;
    std::unique_ptr<juce::Drawable> mark;
    juce::TextButton brand { "LoopMind" };
    juce::TextButton play, record { "Record Loop" }, tap { "Tap" }, metronome { "Start Click" }, timeSig, presets;
    juce::TextButton modeButton { "Tempo" };
    juce::Slider tempo { juce::Slider::IncDecButtons, juce::Slider::TextBoxLeft };
    juce::Slider inputMonitor { juce::Slider::LinearHorizontal, juce::Slider::NoTextBox };
    juce::Label inputMonitorLabel { {}, "Live In" };
    juce::ComboBox countIn, quantize, freeBars;
    juce::Label position, cpu, latency, midi;
    juce::TextButton newButton { "New" }, openButton { "Open" }, saveButton { "Save" },
                     settingsButton { "Audio Settings" }, midiButton { "MIDI / FBV" }, mixerButton { "Mixer" };
    juce::Rectangle<int> meterBounds;
    float meterLevel = 0.0f;
    int litBeat = -1;
    int beatCount = 4;
    bool playing = false;
};
} // namespace lm
