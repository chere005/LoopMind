#pragma once

#include "../engine/Engine.h"
#include "../model/Project.h"
#include "PlayPanSlider.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace lm
{
/** App-level hooks the instrument UI needs without plumbing them through every component.
    MainComponent installs them; all are optional and message-thread only. */
namespace InstrumentUi
{
    /** Connected keyboard controllers: { group key, display name }. */
    extern std::function<std::vector<std::pair<juce::String, juce::String>>()> keyboards;
    /** The last instrument preset chosen anywhere (new instrument tracks start on it). */
    extern std::function<int()> lastPreset;
    extern std::function<void (int preset)> presetChosen;
    extern std::function<void (const juce::String&)> showMessage;

    /** Plugin instruments (src/plugins): menu items `firstId + kPluginItemOffset + i` after the
        presets. `pluginInstruments` lists the scanned instrument plugins in that order;
        `choosePlugin` makes the track play plugin i; `openPluginEditor` shows its editor;
        `playingPlugin` is the one the track plays in the list last made (-1: none, or not in it). */
    constexpr int kPluginItemOffset = 500;
    extern std::function<juce::StringArray()> pluginInstruments;
    extern std::function<bool (Engine&, ProjectInfo&, int track, int plugin)> choosePlugin;
    extern std::function<void (int track)> openPluginEditor;
    extern std::function<int (int track)> playingPlugin;

    /** Adds every preset, grouped by category, as items `firstId + preset`, then the plugin
        instruments. */
    void addPresetItems (juce::PopupMenu&, int firstId, int current = -1);
    void addPresetItems (juce::ComboBox&, int firstId);
}

/** The small panel of an instrument track: preset, pan, five macro knobs and the keyboard that
    plays it. Writes straight to the instrument (atomics) and the project. */
class InstrumentPanel : public juce::Component, private juce::Timer
{
public:
    InstrumentPanel (Engine&, ProjectInfo&, int track);
    void paint (juce::Graphics&) override;
    void resized() override;

    std::function<void()> onEdited;

    /** Opens the panel in a call-out box under `target`. */
    static void show (Engine&, ProjectInfo&, int track, juce::Component& target, std::function<void()> onEdited);

private:
    void timerCallback() override;
    void refresh();
    void choosePreset (int preset);

    Engine& engine;
    ProjectInfo& project;
    const int track;
    int shownPreset = -1;
    juce::Label title, midiLabel;
    juce::ComboBox preset, midiIn;
    juce::TextButton editPlugin { "Plugin editor" };
    juce::String shownName;
    std::array<juce::Slider, kInstrumentMacros> knobs;
    std::array<juce::Label, kInstrumentMacros> knobNames;
    PlayPanSlider pan;
    juce::Label hint;
};
} // namespace lm
