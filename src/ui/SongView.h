#pragma once

#include "../engine/Engine.h"
#include "../model/AppModeFocus.h"
#include "../model/Project.h"
#include "../model/SongLayout.h"
#include "../model/SongModel.h"
#include "../stems/StemModelFile.h"
#include "../stems/StemSplitter.h"
#include "TrackHeader.h"
#include "ClickRow.h"
#include "MidiEditor.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <array>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <vector>

namespace lm
{
/** The SONG pane: a multitrack timeline. Header (snap, stop at end, zoom; Play and the position are the top bar's), bar / beat
    ruler, one lane per track with the track's items. Loops and scenes are dragged in from the
    LOOPER (loopDragOver / loopDrop: {kind: "clip", track, scene} / {kind: "scene", scene}); every edit
    goes through SongModel, a mouse drag being one undo step. Message thread only. */
class SongView : public juce::Component,
                 public juce::FileDragAndDropTarget,
                 private juce::Timer,
                 private juce::ScrollBar::Listener
{
public:
    SongView (Engine&, ProjectInfo&, SongModel&);
    ~SongView() override;

    /** Double-click / "Edit..." on an item. */
    std::function<void (int itemId)> onEditItem;
    /** The user works in the Song by a route that is not a click inside it: a SONG track was selected,
        audio files or a loop were dropped on it. The mode follows (MainComponent). */
    std::function<void (WorkFocus)> onWorking;
    /** A short status message (a toast, never a dialog). */
    std::function<void (const juce::String&)> onMessage;

    /** The track headers' hooks. A lane is a SONG track: `track` indexes SongModel's track list. */
    std::function<void()> onProjectEdited;
    /** The project's undo holds the item's recording as it is (MidiEditSession::keepOriginal). */
    std::function<bool (int itemId)> onKeepItem;
    /** The open MIDI editor's visit, or null. */
    MidiEditSession* midiEdit() const;
    std::function<void (int songTrack)> onEditSongTrackFx;
    std::function<void()> onSongTrackVocalsChanged;   // a lane's chain became another one: an open mixer shows it
    void setChannelNames (const juce::StringArray& inputs, const juce::StringArray& outputs,
                          const juce::BigInteger& activeInputs);

    /** The toolbar moves up into the pane's title row, which this view then covers: keep `left` and `right` px
        of it free. Left 0: a toolbar row of its own, with `right` px free (PaneArea::setTitleRowToolbar). */
    void setTitleRow (int left, int right);

    /** Play / stop the song transport (Space in the SONG view; the top bar's Play and Space in Song mode). */
    void togglePlay();
    void toggleLoop();
    void resetLoop();
    void setLoopRange (int64_t first, int64_t last, bool enabled);
    /** Back to the start of the song, and of the view (Home). */
    /** The top bar's button and Home: stop (a running take ends and is kept) and put the playhead at
        the start of the selected items, else of the loop region when it is on, else of the song. Again
        while it rests there: the start of the song. The view follows. */
    void stopAndReturn();
    /** Home: once per press. A held key repeats, which would alternate between the two places. */
    void homePressed();
    /** The song changed (any edit, undo, load): prune the selection and repaint. */
    void songChanged();
    /** The click's row (the app's own multitrack-demo-click check presses its switch). */
    ClickRow& songClickRow() noexcept { return clickRow; }
    /** Sync controls and playhead for a snapshot taken between timer ticks. */
    void refreshNow() { songChanged(); timerCallback(); }
    /** Move the song's playhead (also shown at once while stopped). */
    void locate (int64_t sample);
    void setSelection (std::vector<int> ids);
    const std::vector<int>& selection() const noexcept { return selected; }
    /** Does `c` (the focused component) belong to this view? */
    bool owns (const juce::Component* c) const noexcept { return c == this || isParentOf (c); }
    /** The snap setting (the EDIT view follows it). */
    SongLayout::Snap snapSetting() const noexcept { return snap; }
    bool stopsAtEnd() const noexcept { return stopAtEnd.getToggleState(); }
    /** Show a scene stack's loops as one sub-row each under its lane (view state, not saved). */
    void setStackExpanded (int stack, bool expand);
    bool isStackExpanded (int stack) const noexcept { return expanded.count (stack) != 0; }

    void paint (juce::Graphics&) override;
    void paintOverChildren (juce::Graphics&) override;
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
    /** The Looper header's Add to Song button uses the same printing and snap rules as drag and drop. */
    void addLoopAtPlayhead (int track, int scene);

    /** Audio files dropped from the desktop (wav, aif, aiff, flac, ogg, mp3, m4a): decoded on a
        worker thread, then one item per file at the drop lane and snapped place, end to end. */
    bool isInterestedInFileDrag (const juce::StringArray& files) override;
    void fileDragEnter (const juce::StringArray& files, int x, int y) override;
    void fileDragExit (const juce::StringArray& files) override;
    void filesDropped (const juce::StringArray& files, int x, int y) override;

    /** "Split stems" for item `id`: a one-time model download if needed, then the split. */
    void splitStems (int id);
    /** "Edit MIDI": the piano roll of an instrument take (one window at a time). */
    void openMidiEditor (int id);
    bool stemWorkRunning() const noexcept { return stemJob != nullptr || modelDownload != nullptr; }

private:
    struct MemberStrip;
    struct StemPanel;
    struct DropLoader;
    enum class Part { None, Body, EdgeLeft, EdgeRight, FadeIn, FadeOut, Toggle };
    /** `block`: the whole-stack block on its lane's main row (id = the stack's first member);
        `member`: a stack member on its own sub-row. */
    struct Hit { int id = 0; Part part = Part::None; bool block = false, member = false; };
    /** A scene stack: its members' extent and ids (song order), on the lane `track`. */
    struct StackInfo { int stack = 0, track = 0; int64_t start = 0, end = 0; std::vector<int> ids; };
    struct Drag
    {
        Part part = Part::None;
        bool range = false, scrub = false, moved = false, gesture = false, copy = false, addedToSelection = false;
        bool block = false, member = false;   // the press was on a stack block / on a member's sub-row
        int anchor = 0, pressLane = 0;
        juce::Point<int> start, last;   // the press and the latest mouse position
        int64_t viewStart = 0;          // the view's left edge at the press (autoscroll moves it)
        std::vector<SongItem> orig;   // the items at the press (the selection for a body drag)
    };
    struct GhostItem { int track = 0; int64_t start = 0, length = 0; juce::String label; bool stack = false; };
    struct PeakEntry { std::weak_ptr<const SongTake> take; SongLayout::Peaks peaks; };

    void timerCallback() override;
    void scrollBarMoved (juce::ScrollBar*, double newRangeStart) override;

    // geometry
    int numTracks() const noexcept;
    double xOf (int64_t sample) const noexcept { return (double) timeLeft + (double) (sample - viewStart) * pps; }
    int64_t sampleAt (double x) const noexcept;
    /** The top of lane `lane` (n: the bottom of the last): a lane is its main row plus one
        sub-row per member of each expanded stack on it. */
    int laneTopOf (int lane) const noexcept;
    int contentHeight() const noexcept;
    int laneAtY (int y, bool clampIt) const noexcept;
    void rebuildRows();
    void syncStrips();
    const StackInfo* stackOf (int stack) const noexcept;
    juce::Rectangle<float> itemRect (const SongItem&) const noexcept;
    juce::Rectangle<float> stackRect (const StackInfo&) const noexcept;
    juce::Rectangle<float> memberRect (const SongItem&, int lane, int row) const noexcept;
    static juce::Rectangle<float> toggleRect (juce::Rectangle<float> block) noexcept;
    juce::String stackLabel (const StackInfo&) const;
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
    /** The click's beats along its row, on the ruler's grid. */
    void paintClickLane (juce::Graphics&);
    void paintTrackColumn (juce::Graphics&);
    /** `where` (a stack member's sub-row): the compact look, no title band or fade handles. */
    void paintItem (juce::Graphics&, const SongItem&, bool isSelected, const juce::Rectangle<float>* where = nullptr);
    void paintStack (juce::Graphics&, const StackInfo&, bool isSelected);
    void drawWave (juce::Graphics&, const SongItem&, juce::Rectangle<float> wave, juce::Colour);
    void paintGhosts (juce::Graphics&);
    void paintPlayhead (juce::Graphics&);
    /** The take being recorded, growing in red on its lane (Engine::songRecordPeaks). */
    void paintRecording (juce::Graphics&, int track);
    /** While a take runs: the LOOPER loops heard so far, as outlined boxes growing to the playhead on their scene's lane. */
    void paintCaptureSpans (juce::Graphics&);
    void repaintHeaders();
    void refreshStemsButton();
    void deleteTrack (int lane);
    void dragLane (int lane, juce::Point<int> position, bool ended);
    /** The built-in sound the keys play now, else the last one chosen, else the default. */
    int keysSound() const;
    void renameTrack (int lane);
    const SongLayout::Peaks& peaksFor (const std::shared_ptr<const SongTake>&);
    juce::String itemName (const SongItem&) const;
    juce::String trackName (int track) const;

    // editing
    SongLayout::Snap snapMode() const noexcept { return snap; }
    int64_t snapped (int64_t sample, bool force = false) const;
    void applyDrag (int x, int y);
    /** Scroll toward an edge the mouse is near (px/tick, 0 = none). */
    int edgeScroll (int x) const noexcept;
    void showItemMenu (int id, bool block);
    void beginModelDownload (int id);
    void beginSplit (int id);
    void finishSplit (int id, const StemResult&);
    void stemFailed (const juce::String& why);
    void cancelStemWork();
    void finishDrop();
    void selectGroup (const std::vector<int>& ids, bool add);
    void toggleStack (int stack);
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
    juce::TextButton loopButton { "Loop" }, stemsButton { "Stems" };
    double loopSampleRate = 0.0;
    int64_t rangeFirst = 0, rangeLast = 0;
    juce::TextButton snapBar { "Bar" }, snapBeat { "Beat" }, snapOff { "Off" },
        zoomOut { "-" }, zoomIn { "+" }, stopAtEnd { "Stop at end" };
    juce::ScrollBar hbar { false }, vbar { true };
    juce::Component headerHost;   // clipped to the name column; the headers scroll inside it
    std::array<std::unique_ptr<TrackHeader>, kMaxSongTracks> headers;
    AddIconButton addAudio { TrackIcon::Audio, "Add audio lane" }, addInstrument { TrackIcon::Instrument, "Add instrument lane" };
    juce::TextButton armFirst { "R" };
    ClickRow clickRow { engine, true };
    std::pair<bool, bool> clickShown;   // what the click's row was last drawn for: on, heard
    int laneDragFrom = -1, laneDragTo = -1;   // a header being dragged, and the lane it is over
    int shownTracks = 0, headerTick = 0;

    // layout (set by resized)
    juce::Rectangle<int> panel, laneArea, rulerArea, clickArea, nameArea, snapLabelArea;   // clickArea: the click's row, header included
    int titleLeft = 0, titleRight = 0;   // the toolbar is in the pane's title row (kTitleRow), between these
    int timeLeft = 0, timeRight = 0, laneHeight = 64, scrollY = 0, headerHeight = 38;
    static constexpr int kTitleRow = 32, kToolbarRow = 28, kRulerHeight = 24, kNameWidth = 200, kMinLane = 108, kBar = 12, kSubRow = 34, kAddRow = 40;

    // rows (rebuilt by rebuildRows: the stacks, which are expanded, where every lane starts)
    std::vector<int> laneTops;                            // numTracks + 1 entries, from the lane area's top
    std::vector<StackInfo> stacks;
    std::map<int, size_t> stackIndex;                     // stack id -> stacks[]
    std::vector<std::vector<int>> laneMembers;            // per lane: the members shown on sub-rows, in order
    std::map<int, std::pair<int, int>> memberSlot;        // member id -> (lane, row)
    std::set<int> expanded;                               // stack ids shown expanded
    std::map<int, std::unique_ptr<MemberStrip>> strips;   // the sub-rows' controls, by member id

    // view
    double pps = 0.0;           // pixels per sample
    int64_t viewStart = 0;      // the timeline sample at timeLeft
    bool zoomSet = false;
    SongLayout::Snap snap = SongLayout::Snap::Bar;

    std::vector<int> selected;
    SongClipboard clipboard;   // copies: the originals may be deleted after copying
    int clickLane = -1;                // the lane last clicked since the copy (-1: none)
    int64_t clickSample = 0;
    Drag drag;
    std::vector<GhostItem> ghosts;
    std::map<const SongTake*, PeakEntry> peakCache;

    juce::var dropDescription;   // the loop being dragged over the lanes (autoscroll keeps its ghost current)
    juce::Point<int> dropPosition;
    bool dropActive = false;

    // Split stems / dropped files (all heavy work on their own threads)
    std::unique_ptr<StemPanel> stemPanel;
    std::unique_ptr<StemModelFile::Download> modelDownload;
    std::unique_ptr<StemJob> stemJob;
    std::unique_ptr<DropLoader> dropLoader;
    bool filesOver = false;
    std::unique_ptr<MidiEditWindow> midiWindow;
    int midiItem = 0;

    int hoverId = 0;
    bool recordingShown = false;
    bool homeHeld = false;
    int64_t shownPosition = 0, pendingLocate = -1;
    int shownPlayX = -1000;
};
} // namespace lm
