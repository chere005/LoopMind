#pragma once

#include "../engine/Engine.h"
#include "../model/PaneLayout.h"
#include "CpuLoad.h"
#include "LoopMindLookAndFeel.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
/** Transport above the layout presets. The transport target, board mode and visible
    panes are independent. Changing a layout never issues an engine command. */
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

    std::function<void()> onUndo, onRedo, onMixdown, onStems;
    std::function<void()> onProjectDirectory, onNew, onOpen, onSave, onSaveAs, onSettings, onMidi, onMixer, onMetronome, onAbout, onPlugins;
    /** The LoopMind menu's Board submenu (ids 100 and up) and its pick. */
    std::function<juce::PopupMenu()> boardMenu;
    std::function<void (int)> onBoardMenu;
    std::function<void (float)> onInputMonitorLevelChanged;
    /** The OUT slider moved the master level (the project is edited: it is saved with it). */
    std::function<void()> onMasterVolumeChanged;
    static constexpr int kHeight = 104;
    std::function<void (PanePreset)> onPreset;
    std::function<void (Pane)> onPaneToggle;
    std::function<void()> onResetSplit, onRestore, onBoardMode, onRevealTarget;
    std::function<void (juce::Component&)> onLayoutMenu;
    /** Song mode: Play / Stop runs the song transport, Record punches the armed tracks or falls back to the selected track. */
    std::function<void()> onSongPlay, onSongRecord;
    /** Multitrack only: stop and go to the beginning (of the selection, the loop region or the song). */
    std::function<void()> onSongReturn;
    void setPanes (const PaneLayout&);
    void setTargetName (const juce::String& name);

    /** The LoopMind menu and the recording menu (also for the snapshots). */
    juce::PopupMenu appMenu() const;
    juce::PopupMenu recordingMenu() const;

private:
    void refreshSongRecordText();
    void post (Command::Type type, int64_t i64 = 0, double value = 0.0);
    void showAppMenu();
    void showRecordingMenu (juce::Component& target);
    void recordingChosen (int item);
    void applyPreset (int index);

    Engine& engine;
    std::unique_ptr<juce::Drawable> mark;
    juce::TextButton brand, saveButton { "Save" }, mixerButton { "Mixer" };
    juce::TextButton toStart, play, record { "Record Loop" }, metronome { "Start Click" }, timeSig;
    MenuButton modeButton { "Free", MenuButton::Glyph::Chevron };
    bool songShown = false;
    bool recordNarrow = false;   // the Multitrack's Record button has no room for its long name
    std::unique_ptr<juce::LookAndFeel> layoutPickerLook;
    juce::ComboBox layoutPicker;
    struct PaneButton final : juce::TextButton
    {
        PaneButton (Pane p, const char* key)
            : juce::TextButton (paneName (p)), pane (p), shortcut (key) {}
        void paintButton (juce::Graphics&, bool over, bool down) override;
        const Pane pane;
        const juce::String shortcut;
        bool exclusive = false;
    };
    PaneButton looper { Pane::Looper, "F6" }, songPane { Pane::Song, "F10" },
               pedalsPane { Pane::Pedalboard, "F7" }, keysPane { Pane::Keys, "F8" }, editor { Pane::Edit, "F11" };
    const std::array<PaneButton*, 5> paneButtons { &looper, &songPane, &editor, &pedalsPane, &keysPane };
    MenuButton layoutButton;
    juce::TextButton resetSplit { "Reset split" }, boardMode, revealTarget;
    juce::Rectangle<int> targetBounds, layoutLabel, panesLabel;
    juce::String targetName;
    PaneLayout shownPanes;
    void layoutWorkspaceBar();
    juce::Slider tempo { juce::Slider::IncDecButtons, juce::Slider::TextBoxLeft };
    juce::Slider inputMonitor { juce::Slider::LinearHorizontal, juce::Slider::NoTextBox };
    juce::Label inputMonitorLabel { {}, "IN" };
    /** The master level, kept in step with the mixer's Master strip and fader 9 (the engine holds it). */
    juce::Slider masterVolume { juce::Slider::LinearHorizontal, juce::Slider::NoTextBox };
    juce::Label masterVolumeLabel { {}, "OUT" };
    struct CpuButton final : juce::TextButton
    {
        void refresh (double average, float peak, uint32_t overloads);
        void paintButton (juce::Graphics&, bool over, bool down) override;

        CpuLoad load;
        CpuLoad::Level level = CpuLoad::Level::Normal;
        double nextTooltipMs = 0.0;
        float recentPeak = 0.0f;
    };
    CpuButton cpu;
    juce::Label position, latency, midi, sceneLoop;
    juce::Rectangle<int> statusArea;
    /** Show the MIDI and audio device descriptions when they fit. */
    void layoutStatus();
    juce::Rectangle<int> meterBounds;
    float meterLevel = 0.0f;
    int litBeat = -1;
    int beatCount = 4;
    bool playing = false;
};
} // namespace lm
