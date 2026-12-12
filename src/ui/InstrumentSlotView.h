#pragma once

#include "../engine/Engine.h"
#include "../model/InstrumentTracks.h"
#include "../model/Project.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <memory>
#include <vector>

namespace lm
{
/** A track's instrument slot, chosen like an effect: None (the audio input), a built-in
    preset or a plugin instrument, its On switch, prev / next preset, its five macro knobs and
    Edit (the plugin's editor, or the instrument panel's keyboard choice).

    Two looks over the same slot:
      Mixer: the first row of the mixer's track FX panel (a menu with every sound);
      Keys:  the Keys view's picker (category tabs, one button per sound, a New instrument
             track button), following the keys' track (InstrumentTracks::keysTrack). */
class InstrumentSlotView : public juce::Component, private juce::Timer
{
public:
    enum class Style { Mixer, Keys };

    InstrumentSlotView (Engine&, ProjectInfo&, Style);
    ~InstrumentSlotView() override;

    /** The track to show (Mixer). The Keys look follows the keys' track instead. */
    void setTrack (int track);
    int getTrack() const noexcept { return track; }
    /** Height the look needs at `width`. */
    int preferredHeight (int width) const;
    /** One sound menu instead of the category and preset rows, retaining the macros. */
    int compactHeight() const { return hasInstrument() ? 90 : 40; }
    void refresh();

    /** The slot changed (the project is unsaved). */
    std::function<void()> onEdited;
    /** The preferred height changed (an instrument came or went). */
    std::function<void()> onHeightChanged;

    /** Message thread: put a choice in `track`'s slot. `choice`: kNoInstrument, a preset index,
        or InstrumentUi::kPluginItemOffset + a plugin instrument. False if refused. */
    static bool choose (Engine&, ProjectInfo&, int track, int choice);

    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;

private:
    void timerCallback() override;
    void rebuildMenu();
    void rebuildSoundButtons();
    void pick (int choice);
    void showCategory (InstrumentTracks::PickerCategory);
    int knobsHeight() const;
    bool hasInstrument() const;

    Engine& engine;
    ProjectInfo& project;
    const Style style;
    int track = 0;
    int shownPreset = -2;
    juce::String shownName;
    bool shownHasInstrument = false;
    juce::StringArray pluginNames;
    int refreshTicks = 0;
    InstrumentTracks::PickerCategory category = InstrumentTracks::PickerCategory::Pianos;
    bool categoryChosen = false;   // a tab click: keep it until the instrument changes

    juce::Label heading, status;
    juce::ComboBox sound;                             // Mixer and short Keys panes
    juce::TextButton power { "On" }, edit { "Edit" }, prev, next, none { "None" },
                     newTrack { "New instrument track" };
    std::array<juce::TextButton, (size_t) InstrumentTracks::kPickerCategories> tabs;   // Keys
    std::vector<std::unique_ptr<juce::TextButton>> sounds;                              // Keys
    std::vector<int> soundChoices;
    std::array<juce::Slider, kInstrumentMacros> knobs;
    std::array<juce::Label, kInstrumentMacros> knobNames;
    juce::Rectangle<int> soundsArea, knobArea;
};
} // namespace lm
