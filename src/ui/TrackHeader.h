#pragma once

#include "../engine/Engine.h"
#include "../model/Project.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
/** Track header column: name, input, output, monitor, edit and replay FX, mute, solo,
    volume, pan. Writes straight to the engine's TrackParams atomics. */
class TrackHeader : public juce::Component
{
public:
    TrackHeader (Engine& e, ProjectInfo& info, int trackIndex);

    void setChannelNames (const juce::StringArray& inputs, const juce::StringArray& outputs,
                          const juce::BigInteger& activeInputs);
    void refresh();   // pull state from the engine (e.g. volume moved by the expression pedal)

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;

    std::function<void()> onEdited;
    std::function<void()> onEditFx;
    std::function<void()> onDuplicate;
    std::function<void (int channel, bool stereo)> onInputChosen;   // the user picked an input

private:
    static constexpr int kInstrumentItemBase = 1000;   // input selector ids of the instrument presets
    static constexpr int kChangeBase = 2000, kAddBase = 3000;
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
    juce::ComboBox input, output;
    juce::TextButton monitor { "MON" }, fx { "FX" }, replayFx { "Replay FX" }, mute { "M" }, solo { "S" };
    juce::Slider volume { juce::Slider::LinearHorizontal, juce::Slider::NoTextBox };
    juce::Slider pan { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::NoTextBox };
};
} // namespace lm
