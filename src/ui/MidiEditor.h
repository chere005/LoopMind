#pragma once

#include "../model/MidiClip.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <atomic>
#include <functional>
#include <memory>
#include <vector>

namespace lm
{
class Engine;
struct ProjectInfo;
class SongModel;

/** What a MidiEditor edits: a LOOPER cell's take or a Multitrack item's (docs/DESIGN.md "MIDI editing"). */
struct MidiEditTarget
{
    juce::String title;                                    // "Keys / Scene 1"
    MidiGrid grid;
    double rate = 48000.0;                                 // the clip rate the take renders at
    std::function<std::shared_ptr<MidiClip>()> load;       // the MIDI as it is now (null: gone)
    std::function<juce::String()> blocked;                 // why an edit cannot be applied now (empty: it can)
    std::function<uint64_t()> revision;                    // changes whenever the MIDI changes
    std::function<bool()> applying;                        // an applied edit has not reached the take yet
    /** Message thread: put `clip` and its render in place. */
    std::function<bool (std::shared_ptr<const MidiClip>, std::vector<float>& left, std::vector<float>& right,
                        juce::String& error)> apply;
    std::function<int64_t()> playhead;                     // the clip sample playing now, or -1

    /** A LOOPER cell; empty `error` and a target when it can be edited. */
    static std::unique_ptr<MidiEditTarget> forLoop (Engine&, ProjectInfo&, int track, int scene, juce::String& error);
    /** A Multitrack item. */
    static std::unique_ptr<MidiEditTarget> forSongItem (Engine&, SongModel&, int itemId, juce::String& error);
};

/** "Edit MIDI": a piano roll for one instrument take. Click selects (Shift adds), drag moves (on the
    grid; Alt: free), drag a note's right edge to change its length, double-click adds a note,
    Delete removes, the lane below sets velocities. Each finished edit is rendered on a worker with
    the take's instrument and swapped into the loop or item; its own undo (Ctrl / Cmd+Z) steps
    back through the visit, the project's undo restores the take as it was before it. */
class MidiEditor : public juce::Component,
                   private juce::Timer
{
public:
    explicit MidiEditor (std::unique_ptr<MidiEditTarget>);
    ~MidiEditor() override;

    /** Close once the last edit is in place (the window's close button, Close, Escape). */
    void requestClose();
    std::function<void()> onClose;          // the owner deletes the window (asynchronously)
    std::function<void()> onEdited;         // the project changed (unsaved)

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
    void reload (const juce::String& why);
    void edited (const MidiClip& before);
    void undo();
    void redo();
    void removeSelected();
    void quantizeSelected();
    void transposeSelected (int semitones);
    void nudgeSelected (int steps);
    void startRender();
    void updateControls();
    void fitView();
    void setStatus (const juce::String& text, juce::Colour colour);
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

    std::unique_ptr<MidiEditTarget> target;
    MidiClip current;
    MidiHistory history;
    std::vector<uint32_t> selected;
    bool editable = true, closeRequested = false, awaitingBind = false, appliedOnce = false;
    uint64_t baseline = 0;
    juce::String status;
    juce::Colour statusColour;

    // renders: one at a time on a worker, the newest version wins
    struct Render
    {
        MidiClip clip;
        uint64_t version = 0;
        std::vector<float> left, right;
        juce::String error;
        bool ok = false;
    };
    uint64_t version = 0, renderedVersion = 0, appliedVersion = 0;
    double renderDue = 0.0;
    bool rendering = false;
    std::shared_ptr<Render> ready;
    std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>> (true);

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

    juce::Label title, subtitle, gridLabel;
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
