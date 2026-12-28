#pragma once

#include "../engine/Engine.h"
#include "../model/InstrumentTracks.h"
#include "../model/Project.h"
#include "AddButtons.h"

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
      Keys:  the Keys view's picker, following the keys' track (InstrumentTracks::keysTrack), as two
             panels with the keyboard between them: a category menu over one button per sound on the
             left; the slot (previous / next, On, Edit), its knobs and + instrument track on the right. */
class InstrumentSlotView : public juce::Component, private juce::Timer
{
public:
    enum class Style { Mixer, Keys };

    InstrumentSlotView (Engine&, ProjectInfo&, Style);
    ~InstrumentSlotView() override;

    /** The track to show (Mixer). The Keys look follows the keys' track instead. */
    void setTrack (int track);
    int getTrack() const noexcept { return track; }
    /** Height the Mixer look needs. */
    int preferredHeight() const;

    /** Keys: the narrowest panel, and the lowest at which the built-in sounds and the knobs all show. */
    static constexpr int kMinimumSide = 172, kMinimumPanelHeight = 263, kKeyboardGap = 8;
    /** Keys: the panels' widths; the keyboard goes between them (0 leaves a panel out). */
    void setSides (int left, int right);
    juce::Rectangle<int> keyboardArea() const noexcept { return middle; }
    /** Keys: what does not fit as laid out now, with every category in turn (snapshot checks). */
    juce::String layoutProblem();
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
    bool hitTest (int x, int y) override;

private:
    void timerCallback() override;
    void rebuildMenu();
    void rebuildSoundButtons();
    void showCategoryMenu();
    void showMoreSounds();
    void layoutKeys();
    void layoutKnob (int index, juce::Rectangle<int> cell);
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
    bool categoryChosen = false;   // picked in the menu: keep it until the instrument changes

    juce::Label heading, status, owner;               // owner: the track (Keys)
    juce::ComboBox sound;                             // Mixer
    juce::TextButton power { "On" }, edit { "Edit" }, prev, next, more { "More..." };
    MenuButton categoryMenu { "Pianos", MenuButton::Glyph::Chevron };                   // Keys
    AddIconButton newTrack { TrackIcon::Instrument, "New instrument track" };           // Keys
    std::vector<std::unique_ptr<juce::TextButton>> sounds;                              // Keys
    size_t shownSounds = 0;   // the rest are under More...
    std::vector<int> soundChoices;
    std::array<juce::Slider, kInstrumentMacros> knobs;
    std::array<juce::Label, kInstrumentMacros> knobNames;
    int leftSide = kMinimumSide, rightSide = kMinimumSide;
    juce::Rectangle<int> middle;
};
} // namespace lm
