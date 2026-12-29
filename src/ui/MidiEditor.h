#pragma once

#include "../model/MidiEditSession.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <memory>
#include <vector>

namespace lm
{
/** "Edit MIDI": a piano roll for one instrument take. Click selects (Shift adds), drag moves (on the
    grid; Alt: free), drag a note's right edge to change its length, double-click adds a note,
    Delete removes, the lane below sets velocities. Each finished edit is rendered on a worker and
    swapped into the loop or item (MidiEditSession): a loop is recorded again with the sound its track
    has now, which the line under the title says. Its own undo (Ctrl / Cmd+Z) steps back through the
    visit, the project's undo restores the take as it was before it. */
class MidiEditor : public juce::Component,
                   private juce::Timer
{
public:
    /** `acceptedGaps`: the MidiGap bits the player has agreed to lose. */
    explicit MidiEditor (std::unique_ptr<MidiEditTarget>, uint8_t acceptedGaps = 0);
    ~MidiEditor() override;

    /** The player's Close (the window's close button, Close, Escape): once the last edit is in place. */
    void requestClose();
    /** Another take is to be opened: close once every edit is in, never without one. */
    void requestCloseWhenIn();
    std::function<void()> onClose;          // the owner deletes the window (asynchronously)
    std::function<void()> onEdited;         // the project changed (unsaved)
    MidiEditSession& edit() noexcept { return session; }

    /** Snapshot demo: select these notes. */
    void select (const std::vector<uint32_t>& ids);
    const MidiClip& clip() const noexcept { return current; }
    /** What is wrong with the layout at this size (empty: nothing); the snapshot check. */
    juce::String layoutProblem() const;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    bool keyPressed (const juce::KeyPress&) override;

private:
    void timerCallback() override;
    void reload();
    void edited (const MidiClip& before);
    void undo();
    void redo();
    void removeSelected();
    void quantizeSelected();
    void transposeSelected (int semitones);
    void nudgeSelected (int steps);
    bool editable() const noexcept { return session.editable(); }
    void updateControls();
    void fitView();
    std::vector<uint32_t> selection() const;
    std::vector<uint32_t> targetIds() const;   // the selection, or every note when none is selected

    // geometry
    juce::Rectangle<float> rollArea() const;
    juce::Rectangle<float> velocityArea() const;
    float xOf (double t) const;
    double tOf (float x) const;
    float yOf (int pitch) const;
    int pitchOf (float y) const;
    float rowHeight() const;
    std::vector<juce::Rectangle<float>> noteRects (const MidiNote&) const;
    const MidiNote* noteAt (juce::Point<float>, bool& onEdge) const;
    int64_t snapTime (double t, bool free) const;
    int64_t stepSamples() const;

    MidiEditSession session;
    MidiEditTarget& target = session.target();
    MidiClip& current = session.clip;      // the notes on screen
    std::vector<uint32_t> selected;
    juce::String status;                   // as painted
    juce::Colour statusColour;

    // view
    double viewStart = 0.0, viewLength = 1.0;
    int lowPitch = 48, highPitch = 84;

    // mouse
    enum class Drag { None, Move, Resize, Marquee, Velocity };
    Drag drag = Drag::None;
    MidiClip dragBase;
    uint32_t dragNote = 0;
    juce::Point<float> dragFrom;
    juce::Rectangle<float> marquee;
    std::vector<uint32_t> marqueeBase;
    bool dragChanged = false;

    juce::Label title, subtitle, renewal, gridLabel;
    juce::TextButton undoButton { "Undo" }, redoButton { "Redo" }, quantizeButton { "Quantize" },
                     zoomOut { "-" }, zoomIn { "+" }, fitButton { "Fit" }, deleteButton { "Delete" }, closeButton { "Close" };
    juce::ToggleButton quantizeEnds { "Lengths too" };
    juce::ComboBox gridChoice;
    juce::TooltipWindow tooltips { this, 600 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiEditor)
};

/** The editor's own top-level window (non-modal). */
class MidiEditWindow : public juce::DocumentWindow
{
public:
    MidiEditWindow (const juce::String& name, MidiEditor* editor);
    void closeButtonPressed() override;
    MidiEditor* getEditor() const;
};
} // namespace lm
