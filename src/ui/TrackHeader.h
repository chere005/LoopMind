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
    TrackHeader (Engine& e, ProjectInfo& info, int trackIndex);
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

    /** The header's menu (right-click or the more button; also for the snapshots). */
    juce::PopupMenu trackMenu();

private:
    static constexpr int kInputBase = 1000, kOutputBase = 1500, kChangeBase = 2000, kAddBase = 3000;
    void showTrackMenu (juce::Component* target);
    void trackMenuChosen (int result, int lastPreset);
    void chooseInstrument (int preset);
    void showInstrumentPanel();
    void rebuildInputCombo();
    void refreshInputSelection();
    void rebuildOutputCombo();
    static void styleToggle (juce::TextButton& b, juce::Colour onColour);

    Engine& engine;
    ProjectInfo& project;
    const int track;
    juce::StringArray inputNames, outputNames;
    juce::BigInteger activeInputChannels;
    std::array<juce::String, kMixerBusCount> busNames;

    juce::Label name, fxSummary;
    // the input and output choices (not on screen: the menu lists their items)
    juce::ComboBox input, output;
    juce::TextButton monitor { "MON" }, mute { "M" }, solo { "S" };
    MenuButton more;
    juce::Slider volume { juce::Slider::LinearHorizontal, juce::Slider::NoTextBox };
    juce::Slider pan { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox };
    juce::String summaryText;
    bool compact = false;
    void updateNameTooltip();
};
} // namespace lm
