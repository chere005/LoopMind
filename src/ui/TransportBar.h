#pragma once

#include "../engine/Engine.h"
#include "../model/PaneLayout.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
class TransportBar : public juce::Component
{
public:
    explicit TransportBar (Engine&);

    /** `peakLoad`: the audio callback's highest load since the last refresh (1 = its whole
        real-time budget); `overloads`: callbacks that overran it (dropouts, heard as crackle). */
    void refresh (double cpuUsage, float peakLoad, uint32_t overloads, const juce::String& latencyText, const juce::String& midiText,
                  bool midiOk, float inputPeak);
    void paint (juce::Graphics&) override;
    void paintOverChildren (juce::Graphics&) override;
    void resized() override;

    std::function<void()> onNew, onOpen, onSave, onSettings, onMidi, onMixer, onMetronome, onAbout, onPlugins;
    std::function<void (float)> onInputMonitorLevelChanged;
    /** A view toggle (LOOPER | KEYS | PEDALBOARD) was clicked: show or hide that pane. */
    std::function<void (Pane)> onPaneToggle;
    /** The Layout button: the arrangement menu. */
    std::function<void (juce::Component&)> onLayoutMenu;
    /** The panes on screen (the toggles light up) and the board mode (marked under its view). */
    void setPanes (const PaneLayout&);

private:
    void post (Command::Type type, int64_t i64 = 0, double value = 0.0);
    void showPresets();
    void applyPreset (int index);

    Engine& engine;
    std::unique_ptr<juce::Drawable> mark;
    juce::TextButton brand { "LoopMind" };
    juce::TextButton play, record { "Record Loop" }, tap { "Tap" }, metronome { "Start Click" }, timeSig, presets;
    juce::TextButton modeButton { "Tempo" };
    juce::TextButton looperView { "LOOPER" }, pedalboardView { "PEDALBOARD" }, keysView { "KEYS" }, layoutButton { "Layout" };
    PaneLayout shownPanes;
    BoardMode markedMode = BoardMode::Loop;
    juce::Slider tempo { juce::Slider::IncDecButtons, juce::Slider::TextBoxLeft };
    juce::Slider inputMonitor { juce::Slider::LinearHorizontal, juce::Slider::NoTextBox };
    juce::Label inputMonitorLabel { {}, "Live In" };
    juce::ComboBox countIn, quantize, freeBars;
    juce::Label position, cpu, latency, midi, sceneLoop;
    juce::TextButton newButton { "New" }, openButton { "Open" }, saveButton { "Save" },
                     settingsButton { "Audio Settings" }, midiButton { "MIDI / FBV" }, mixerButton { "Mixer" },
                     pluginsButton { juce::String::fromUTF8 ("Plugins\xe2\x80\xa6") };
    juce::Rectangle<int> meterBounds;
    float meterLevel = 0.0f;
    float loadShown = 0.0f;
    uint32_t overloadsSeen = 0;
    double lastOverloadMs = -1.0e9;
    int litBeat = -1;
    int beatCount = 4;
    bool playing = false;
};
} // namespace lm
