#pragma once

#include "../engine/LoopRegion.h"
#include "../model/Project.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <array>
#include <functional>

namespace lm
{
/** "Fix loop region": a non-modal editor for one clip (right-click a clip in the grid).

    Shows the recording with its trim markers, the loop as it plays (drag it to slip the
    audio earlier/later), and a zoom on the seam where the take's end joins its start.
    Every change is rendered on the message thread and swapped into the playing loop with
    a short crossfade, so you hear it at once; the audio thread and the footswitches are
    never blocked. All changes of one editor visit are one undo step (Ctrl+Z or the board's
    undo restores the region as it was). OK / Close keeps the edit, Cancel puts the loop
    back, Reset returns every control to zero. */
class LoopRegionEditor : public juce::Component,
                         private juce::Timer
{
public:
    LoopRegionEditor (Engine&, ProjectInfo&, int track, int scene);
    ~LoopRegionEditor() override;

    bool isOpen() const noexcept { return session.isOpen(); }
    int getTrack() const noexcept { return track; }
    int getScene() const noexcept { return scene; }

    /** Keep the edit and close (OK, the window's close button, Escape). */
    void finish();
    /** Put the loop back as it was and close. */
    void cancel();

    std::function<void()> onClose;          // the owner deletes the window (asynchronously)
    std::function<void()> onEdited;         // project changed (unsaved)
    std::function<void (const juce::String&)> onError;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseMove (const juce::MouseEvent&) override;
    bool keyPressed (const juce::KeyPress&) override;

private:
    void timerCallback() override;
    bool reload (const juce::String& why);
    void setEdit (LoopRegionEdit e, bool userChange = true);
    void rebuildPreview();
    void updateControls();
    void applyNow();
    void nudgeSlip (int64_t samples);
    void moveStart (int64_t samples);
    void moveEnd (int64_t samples);
    int64_t snapped (int64_t index, int direction) const;
    int64_t ms (double milliseconds) const;
    int64_t beatSamples() const;
    juce::String msText (int64_t samples, bool sign) const;
    void postUndo (bool redo);
    bool clipEditable() const;

    void paintSource (juce::Graphics&, juce::Rectangle<float>);
    void paintLoop (juce::Graphics&, juce::Rectangle<float>);
    void paintSeam (juce::Graphics&, juce::Rectangle<float>);
    void paintPanel (juce::Graphics&, juce::Rectangle<float>, const juce::String& title);
    int64_t playPhase() const;

    Engine& engine;
    ProjectInfo& project;
    const int track, scene;
    LoopRegionSession session;
    LoopRegionEdit edit;
    std::vector<float> sourceMono, previewMono;
    std::vector<std::pair<float, float>> sourcePeaks, previewPeaks;   // per pixel column
    juce::String status;
    juce::Colour statusColour;

    bool dirty = false, shownUndone = false, paused = false;
    double lastApplyMs = 0.0;
    uint32_t rejectsSeen = 0, lastBlocks = 0;
    int mismatchTicks = 0;

    // mouse
    enum class Drag { None, Slip, Start, End };
    Drag drag = Drag::None;
    int64_t dragOrigin = 0;
    juce::Rectangle<float> sourceArea, loopArea, seamArea;

    juce::Label title, subtitle, lengthInfo, slipLabel, slipValue, trimLabel, startLabel, startValue,
                endLabel, endValue, fadeLabel, trimNote;
    juce::TextButton slipBeatBack { "-1 beat" }, slip10Back { "-10 ms" }, slip1Back { "-1 ms" },
                     slip1Fwd { "+1 ms" }, slip10Fwd { "+10 ms" }, slipBeatFwd { "+1 beat" };
    juce::TextButton start10Back { "-10" }, start1Back { "-1" }, start1Fwd { "+1" }, start10Fwd { "+10" };
    juce::TextButton end10Back { "-10" }, end1Back { "-1" }, end1Fwd { "+1" }, end10Fwd { "+10" };
    juce::ToggleButton snapZero { "Snap to zero crossing" }, recut { "Re-cut the scene's other loops too" };
    juce::Slider seamFade;
    juce::TextButton reset { "Reset" }, cancelButton { "Cancel" }, ok { "OK" };
    juce::TooltipWindow tooltips { this, 600 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LoopRegionEditor)
};

/** The editor's own top-level window (non-modal). Closing it keeps the edit. */
class LoopRegionWindow : public juce::DocumentWindow
{
public:
    LoopRegionWindow (const juce::String& name, LoopRegionEditor* editor);
    void closeButtonPressed() override;
    LoopRegionEditor* getEditor() const;
};
} // namespace lm
