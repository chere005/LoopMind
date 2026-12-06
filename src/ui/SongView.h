#pragma once

#include "../engine/Engine.h"
#include "../model/Project.h"
#include "../model/SongLayout.h"
#include "../model/SongModel.h"
#include "TrackHeader.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <vector>

namespace lm
{
/** The SONG pane: a multitrack timeline. Header (play, position, snap, zoom), bar / beat
    ruler, one lane per track with the track's items. Loops and scenes are dragged in from the
    LOOPER (loopDragOver / loopDrop: {kind: "clip", track, scene} / {kind: "scene", scene}); every edit
    goes through SongModel, a mouse drag being one undo step. Message thread only. */
class SongView : public juce::Component,
                 private juce::Timer,
                 private juce::ScrollBar::Listener
{
public:
    SongView (Engine&, ProjectInfo&, SongModel&);
    ~SongView() override;

    /** Double-click / "Edit..." on an item. */
    std::function<void (int itemId)> onEditItem;

    /** The track headers' hooks (same as the LOOPER grid's). */
    std::function<void()> onProjectEdited;
    std::function<void (int track)> onEditTrackFx;
    std::function<void (int track)> onDuplicateTrack;
    std::function<void()> onRemoveLastTrack;
    std::function<void (int channel, bool stereo)> onTrackInputChosen;
    void setChannelNames (const juce::StringArray& inputs, const juce::StringArray& outputs,
                          const juce::BigInteger& activeInputs);

    /** The song changed (any edit, undo, load): prune the selection and repaint. */
    void songChanged();
    /** Move the song's playhead (also shown at once while stopped). */
    void locate (int64_t sample);
    void setSelection (std::vector<int> ids);
    const std::vector<int>& selection() const noexcept { return selected; }
    /** Does `c` (the focused component) belong to this view? */
    bool owns (const juce::Component* c) const noexcept { return c == this || isParentOf (c); }
    /** The snap setting (the EDIT view follows it). */
    SongLayout::Snap snapSetting() const noexcept { return snap; }
    bool stopsAtEnd() const noexcept { return stopAtEnd.getToggleState(); }

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
    void mouseMagnify (const juce::MouseEvent&, float scaleFactor) override;
    bool keyPressed (const juce::KeyPress&) override;

    /** A loop ({kind: "clip", track, scene} / {kind: "scene", scene}) is dragged from the LOOPER
        (tracked directly by the grid; screen coordinates). Over the view: shows the ghost
        placement and returns true; elsewhere clears it and returns false. */
    bool loopDragOver (const juce::var& what, juce::Point<int> screenPos);
    void loopDragExit();
    /** Drop it at `screenPos`: true if it landed (the new items are then selected). */
    bool loopDrop (const juce::var& what, juce::Point<int> screenPos);

private:
    enum class Part { None, Body, EdgeLeft, EdgeRight, FadeIn, FadeOut };
    struct Hit { int id = 0; Part part = Part::None; };
    struct Drag
    {
        Part part = Part::None;
        bool scrub = false, moved = false, gesture = false, copy = false, addedToSelection = false;
        int anchor = 0, pressLane = 0;
        juce::Point<int> start, last;   // the press and the latest mouse position
        int64_t viewStart = 0;          // the view's left edge at the press (autoscroll moves it)
        std::vector<SongItem> orig;   // the items at the press (the selection for a body drag)
    };
    struct GhostItem { int track = 0; int64_t start = 0, length = 0; juce::String label; };
    struct PeakEntry { std::weak_ptr<const SongTake> take; SongLayout::Peaks peaks; };

    void timerCallback() override;
    void scrollBarMoved (juce::ScrollBar*, double newRangeStart) override;

    // geometry
    int numTracks() const noexcept;
    double xOf (int64_t sample) const noexcept { return (double) timeLeft + (double) (sample - viewStart) * pps; }
    int64_t sampleAt (double x) const noexcept;
    int laneTopOf (int lane) const noexcept { return laneArea.getY() + lane * laneHeight - scrollY; }
    int laneAtY (int y, bool clampIt) const noexcept;
    juce::Rectangle<float> itemRect (const SongItem&) const noexcept;
    Hit hitTest (juce::Point<int>) const;
    juce::Rectangle<float> fadeHandle (const SongItem&, bool fadeIn) const noexcept;
    int64_t viewSamples() const noexcept { return (int64_t) ((double) std::max (1, timeRight - timeLeft) / pps); }
    int64_t totalSamples() const;
    void updateScrollBars();
    void setZoom (double newPps, double anchorX);
    void scrollTo (int64_t start);
    void followPlayhead (int64_t pos);
    void layoutHeader (juce::Rectangle<int> inner);
    void layoutTrackHeaders();

    // painting
    void paintRuler (juce::Graphics&);
    void paintLanes (juce::Graphics&);
    void paintTrackColumn (juce::Graphics&);
    void paintItem (juce::Graphics&, const SongItem&, bool isSelected);
    void paintGhosts (juce::Graphics&);
    void paintPlayhead (juce::Graphics&);
    const SongLayout::Peaks& peaksFor (const std::shared_ptr<const SongTake>&);
    juce::String itemName (const SongItem&) const;
    juce::String trackName (int track) const;
    juce::String positionText() const;

    // editing
    SongLayout::Snap snapMode() const noexcept { return snap; }
    int64_t snapped (int64_t sample, bool force = false) const;
    void applyDrag (int x, int y);
    /** Scroll toward an edge the mouse is near (px/tick, 0 = none). */
    int edgeScroll (int x) const noexcept;
    void showItemMenu (int id);
    void togglePlay();
    void splitAtPlayhead();
    void duplicateSelection();
    void copySelection();
    void cutSelection();
    /** Paste the clipboard with its earliest item at `at` (snapped) on `lane` (-1: the click's, else its own). */
    void paste (int lane, int64_t at);
    void showLaneMenu (int lane, int64_t at);
    void deleteSelection();
    /** Mute (or Reverse) every selected item, all following the first one's new state. */
    void toggleSelected (bool toggleReverse);
    bool isSelected (int id) const noexcept;
    void select (int id, bool add);
    void locateAt (double x);
    bool computeGhosts (juce::Point<int> p, const juce::var& description);
    static bool parse (const juce::var& d, juce::String& kind, int& track, int& scene);

    Engine& engine;
    ProjectInfo& project;
    SongModel& song;

    juce::TextButton play { "Play" }, start { "Start" }, snapBar { "Bar" }, snapBeat { "Beat" }, snapOff { "Off" },
        zoomOut { "-" }, zoomIn { "+" }, stopAtEnd { "Stop at end" };
    juce::ScrollBar hbar { false }, vbar { true };
    juce::Component headerHost;   // clipped to the name column; the headers scroll inside it
    std::array<std::unique_ptr<TrackHeader>, kMaxTracks> headers;
    int shownTracks = 0, headerTick = 0;

    // layout (set by resized)
    juce::Rectangle<int> panel, laneArea, rulerArea, nameArea, readoutArea, snapLabelArea;
    int timeLeft = 0, timeRight = 0, laneHeight = 64, scrollY = 0, headerHeight = 38;
    static constexpr int kRulerHeight = 24, kNameWidth = 200, kMinLane = 78, kBar = 12;

    // view
    double pps = 0.0;           // pixels per sample
    int64_t viewStart = 0;      // the timeline sample at timeLeft
    bool zoomSet = false;
    SongLayout::Snap snap = SongLayout::Snap::Bar;

    std::vector<int> selected;
    std::vector<SongItem> clipboard;   // copies: the originals may be deleted after copying
    int clickLane = -1;                // the lane last clicked since the copy (-1: none)
    int64_t clickSample = 0;
    Drag drag;
    std::vector<GhostItem> ghosts;
    std::map<const SongTake*, PeakEntry> peakCache;

    juce::var dropDescription;   // the loop being dragged over the lanes (autoscroll keeps its ghost current)
    juce::Point<int> dropPosition;
    bool dropActive = false;

    int hoverId = 0;
    int64_t shownPosition = 0, pendingLocate = -1;
    bool wasPlaying = false;
    int shownPlayX = -1000;
};
} // namespace lm
