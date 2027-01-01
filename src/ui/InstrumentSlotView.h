#pragma once

#include "../engine/Engine.h"
#include "../model/InstrumentTracks.h"
#include "../model/Project.h"
#include "AddButtons.h"
#include "PlayPanSlider.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <memory>
#include <vector>

namespace lm
{
/** A track's instrument slot, chosen like an effect: None (the audio input), a built-in
    preset or a plugin instrument, its On switch, prev / next preset, its pan, its five macro knobs and
    Edit (the plugin's editor, or the instrument panel's keyboard choice).

    Two looks over the same slot:
      Mixer: the first row of the mixer's track FX panel (a menu with every sound);
      Keys:  the Keys view's picker, following the keys' track (InstrumentTracks::keysTrack), as two
             panels with the keyboard between them: on the left a small button per sound under its
             group's heading, every group at once (a screen too low for that has a button per group over
             the chosen one's sounds), then None and the plugin instruments; the slot (previous / next, On, Edit), its knobs and + instrument track on the right. */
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

    /** Keys: the narrowest panel, and the lowest at which every built-in sound and the knobs show. */
    static constexpr int kMinimumSide = 172, kMinimumPanelHeight = 272, kKeyboardGap = 8;
    /** Keys: the panels' widths; the keyboard goes between them (0 leaves a panel out). */
    void setSides (int left, int right);
    juce::Rectangle<int> keyboardArea() const noexcept { return middle; }
    /** Keys: what does not fit as laid out now, with every group in turn where they do not all show (snapshot checks). */
    juce::String layoutProblem();
    void refresh();

    /** The slot changed (the project is unsaved). */
    std::function<void()> onEdited;
    /** Edit on a Vocoder: its whole vocal chain. */
    std::function<void (int track)> onEditVocals;
    /** The preferred height changed (an instrument came or went). */
    std::function<void()> onHeightChanged;

    /** Message thread: put a choice in `track`'s slot. `choice`: kNoInstrument, a preset index, a Vocoder
        (InstrumentTracks::kVocoderChoice + i) or InstrumentUi::kPluginItemOffset + a plugin instrument. False if refused. */
    static bool choose (Engine&, ProjectInfo&, int track, int choice);

    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;
    bool hitTest (int x, int y) override;

private:
    void timerCallback() override;
    void rebuildMenu();
    void rebuildSoundButtons();
    void showMoreSounds();
    void layoutKeys();
    void layoutSounds (juce::Rectangle<int> area);
    void setNarrowNames (bool narrow);
    /** The most columns (up to four) in which every name of the group shows whole, at least one. */
    int columnsFor (InstrumentTracks::PickerCategory, int width) const;
    int rowsFor (InstrumentTracks::PickerCategory, int width) const;
    /** Puts the group's sounds in rows from the top of `area` and returns how many found room. */
    int placeSounds (InstrumentTracks::PickerCategory, juce::Rectangle<int>& area, int rowHeight, int maxRows);
    void layoutKnob (int index, juce::Rectangle<int> cell);
    void pick (int choice);
    int knobsHeight() const;
    int panHeight() const { return hasInstrument() ? PlayPanSlider::kHeight : 0; }
    bool hasInstrument() const;
    bool hasVocoder() const { return engine.playsVocoder (track); }   // in the instrument's place
    void turnKnob (int index);

    Engine& engine;
    ProjectInfo& project;
    const Style style;
    int track = 0;
    int shownPreset = -2;
    juce::String shownName;
    int shownKind = 0;   // 0: nothing, 1: an instrument, 2: a Vocoder
    juce::StringArray pluginNames;
    int refreshTicks = 0;
    InstrumentTracks::PickerCategory category = InstrumentTracks::PickerCategory::Pianos;
    bool categoryChosen = false;   // its button was clicked: keep it until the instrument changes
    bool allGroups = false;        // every built-in group shows (Keys, as laid out now)

    juce::Label heading, status, owner;               // owner: the track (Keys)
    juce::ComboBox sound;                             // Mixer
    juce::TextButton power { "On" }, edit { "Edit" }, prev, next, more { "More..." };
    AddIconButton newTrack { TrackIcon::Instrument, "New instrument track" };           // Keys
    // Keys: the sounds, by group; those of a long plugin list without room are under More...
    struct SoundButton
    {
        int choice = 0;
        InstrumentTracks::PickerCategory group = InstrumentTracks::PickerCategory::Pianos;
        std::unique_ptr<juce::TextButton> button;
        bool spare = false;   // a further vocoder: without room, previous / next on Vocoder reach it
    };
    std::vector<SoundButton> sounds;
    bool fewVocoders = false;     // no room for the spare ones
    bool shows (const SoundButton& s, InstrumentTracks::PickerCategory group) const { return s.group == group && ! (fewVocoders && s.spare); }
    void lightSounds();
    std::vector<size_t> hiddenSounds;   // what More... lists
    std::array<juce::Label, InstrumentTracks::kPickerCategories> groupNames;
    std::array<juce::TextButton, InstrumentTracks::kPickerCategories> groupButtons;
    juce::TextButton none { "None" };
    std::array<juce::Slider, kInstrumentMacros> knobs;
    std::array<juce::Label, kInstrumentMacros> knobNames;
    PlayPanSlider pan;
    int leftSide = kMinimumSide, rightSide = kMinimumSide;
    juce::Rectangle<int> middle;
};
} // namespace lm
