#pragma once

#include "../engine/Engine.h"
#include "../model/PaneLayout.h"
#include "LoopMindLookAndFeel.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
/** The top bar, one row: the LoopMind menu (project files, Mixer, Audio settings, MIDI / FBV,
    Plugins, Metronome, About), transport, tempo, the recording mode (its menu holds the first
    loop length, quantize, count-in and the recording presets), the click, the live input, CPU
    and status, and the LOOPER | KEYS | PEDALBOARD view toggles. */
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
    void mouseUp (const juce::MouseEvent&) override;

    std::function<void()> onNew, onOpen, onSave, onSaveAs, onSettings, onMidi, onMixer, onMetronome, onAbout, onPlugins;
    std::function<void (float)> onInputMonitorLevelChanged;
    /** The OUT slider moved the master level (the project is edited: it is saved with it). */
    std::function<void()> onMasterVolumeChanged;
    /** A view toggle (LOOPER | KEYS | PEDALBOARD) was clicked: show or hide that pane. */
    std::function<void (Pane)> onPaneToggle;
    /** The Layout button: the arrangement menu. */
    std::function<void (juce::Component&)> onLayoutMenu;
    /** The LOOP | SONG switch: `true` = Song mode. */
    std::function<void (bool song)> onAppMode;
    /** Song mode: Play / Stop runs the song transport, Record punches in / out on the selected SONG track. */
    std::function<void()> onSongPlay, onSongRecord;
    /** The panes on screen (the toggles light up) and the board mode (marked under its view). */
    void setPanes (const PaneLayout&);

    /** The LoopMind menu and the recording menu (also for the snapshots). */
    juce::PopupMenu appMenu() const;
    juce::PopupMenu recordingMenu() const;

private:
    void post (Command::Type type, int64_t i64 = 0, double value = 0.0);
    void showAppMenu();
    void showRecordingMenu (juce::Component& target);
    void recordingChosen (int item);
    void applyPreset (int index);

    Engine& engine;
    std::unique_ptr<juce::Drawable> mark;
    juce::TextButton brand;
    juce::TextButton play, record { "Record Loop" }, metronome { "Start Click" }, timeSig;
    MenuButton modeButton { "Free", MenuButton::Glyph::Chevron };
    /** Tempo mode only: the count-in before a recording (click: on / off, right-click: bars). */
    juce::TextButton countIn { "No count" };
    int lastCountIn = 1;   // the bars a click turns the count-in back on to
    juce::TextButton loopModeButton { "LOOP" }, songModeButton { "SONG" };
    bool songShown = false;
    juce::TextButton looperView { "LOOPER" }, pedalboardView { "PEDALBOARD" }, keysView { "KEYS" }, songView { "SONG" }, editView { "EDIT" };
    MenuButton layoutButton { {}, MenuButton::Glyph::Chevron };
    PaneLayout shownPanes;
    BoardMode markedMode = BoardMode::Loop;
    juce::Slider tempo { juce::Slider::IncDecButtons, juce::Slider::TextBoxLeft };
    juce::Slider inputMonitor { juce::Slider::LinearHorizontal, juce::Slider::NoTextBox };
    juce::Label inputMonitorLabel { {}, "IN" };
    /** The master level, kept in step with the mixer's Master strip and fader 9 (the engine holds it). */
    juce::Slider masterVolume { juce::Slider::LinearHorizontal, juce::Slider::NoTextBox };
    juce::Label masterVolumeLabel { {}, "OUT" };
    juce::Label position, cpu, latency, midi, sceneLoop;
    juce::Rectangle<int> statusArea;
    juce::String cpuFull, cpuShort;   // CPU text by room: with the peak, or just the average
    /** CPU over MIDI and the device: whole texts only, the least important hidden when they do not fit. */
    void layoutStatus();
    juce::Rectangle<int> meterBounds, modeCaption;
    float meterLevel = 0.0f;
    float loadShown = 0.0f;
    uint32_t overloadsSeen = 0;
    double lastOverloadMs = -1.0e9;
    int litBeat = -1;
    int beatCount = 4;
    bool playing = false;
    bool freeShown = true;
};
} // namespace lm
