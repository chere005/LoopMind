#pragma once

#include "../engine/Engine.h"
#include "../model/Project.h"
#include "LoopMindLookAndFeel.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
/** The colour of SONG track `st` (its Palette::track index in the project). */
inline juce::Colour songTrackColour (const ProjectInfo& info, int st)
{
    return Palette::track (st >= 0 && (size_t) st < info.songTracks.size() ? info.songTracks[(size_t) st].colour : std::max (0, st));
}

/** The pan knob look (ring, arc from the centre, pointer) shared by the SONG view's stack rows. */
juce::LookAndFeel& sharedPanKnobLookAndFeel();

/** Track header column: name, what it plays (input or instrument, effects on), MON, M, S, a
    "more" button, the volume and the pan. The more button and a right-click hold the rest: Edit FX,
    Replay FX, the input and output, duplicate, instruments, remove. Writes straight to the
    engine's TrackParams atomics. */
class TrackHeader : public juce::Component
{
public:
    /** `songTrack`: the header of SONG track `trackIndex` (docs/SONG-TRACKS.md): the same name,
        input, MON / M / S, volume and pan controls writing to its songTrackParams, an FX button for
        its chain, a record-arm dot while it is the selected track, and a menu with Rename / Delete. */
    TrackHeader (Engine& e, ProjectInfo& info, int trackIndex, bool songTrack = false);
    ~TrackHeader() override;

    void setChannelNames (const juce::StringArray& inputs, const juce::StringArray& outputs,
                          const juce::BigInteger& activeInputs);
    void refresh();   // pull state from the engine (e.g. volume moved by the expression pedal)

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;

    std::function<void()> onEdited;
    std::function<void()> onEditFx;
    std::function<void()> onDuplicate;
    /** "Remove last track" (the grid checks the track is the last and empty). */
    std::function<void()> onRemoveLast;
    std::function<void (int channel, bool stereo)> onInputChosen;   // the user picked an input
    // SONG track headers
    std::function<void (const juce::String&)> onRename;   // the name was edited (the model owns the name)
    std::function<void()> onSelect;                        // a click on the header
    std::function<void()> onDelete;                        // "Delete track"
    std::function<bool()> isSelected;                      // the selected track (record target)
    /** Start editing the name (the lane menu's Rename). */
    void beginRename();

    /** The header's menu (right-click or the more button; also for the snapshots). */
    juce::PopupMenu trackMenu();

private:
    static constexpr int kInputBase = 1000, kOutputBase = 1500, kChangeBase = 2000, kAddBase = 3000;
    /** The input selector's last item: this track plays the last instrument chosen instead
        (in place, no new track). Above every input channel id. */
    static constexpr int kInstrumentInputId = 400;
    /** The track menu's "Make this an instrument track (<last>)": the same, in place. */
    static constexpr int kMakeInstrumentItem = 10;
    static juce::String lastPresetName();
    void showTrackMenu (juce::Component* target);
    void trackMenuChosen (int result, int lastPreset);
    void chooseInstrument (int preset);
    void showInstrumentPanel();
    void rebuildInputCombo();
    void refreshInputSelection();
    void rebuildOutputCombo();
    static void styleToggle (juce::TextButton& b, juce::Colour onColour);

    TrackParams& params() const noexcept { return song ? engine.songTrackParams (track) : engine.trackParams (track); }
    juce::String storedName() const;
    juce::Colour colour() const;
    Engine& engine;
    ProjectInfo& project;
    const int track;
    const bool song;
    juce::StringArray inputNames, outputNames;
    juce::BigInteger activeInputChannels;
    std::array<juce::String, kMixerBusCount> busNames;

    juce::Label name, fxSummary;
    // the input and output choices (not on screen: the menu lists their items)
    juce::ComboBox input, output;
    juce::TextButton monitor { "MON" }, mute { "M" }, solo { "S" }, fxButton { "FX" };
    MenuButton more;
    juce::Slider volume { juce::Slider::LinearHorizontal, juce::Slider::NoTextBox };
    juce::Slider pan { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox };
    juce::String summaryText;
    bool compact = false;
    void updateNameTooltip();
};
} // namespace lm
