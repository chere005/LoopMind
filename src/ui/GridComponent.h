#pragma once

#include "TrackHeader.h"
#include "ClickRow.h"
#include "LoopMindLookAndFeel.h"
#include "LoopRegionEditor.h"
#include "MidiEditor.h"
#include "../engine/Engine.h"
#include "../model/Project.h"
#include "../model/LoopStack.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <array>
#include <map>
#include <memory>
#include <set>

namespace lm
{
/** The loop grid: rows = tracks, columns = scenes, scene launch row on top, track headers
    on the left. Painted from the engine's lock-free status at ~30 Hz. */
class GridComponent : public juce::Component,
                      public juce::FileDragAndDropTarget
{
public:
    GridComponent (Engine& e, ProjectInfo& info);
    ~GridComponent() override;

    void refresh();   // called by the UI timer
    void setChannelNames (const juce::StringArray& inputs, const juce::StringArray& outputs,
                          const juce::BigInteger& activeInputs);
    static juce::Point<int> minimumContentSize (int tracks, int scenes);
    /** Height the expanded loop stacks add under their rows, and the click track's row under the
        tracks (add it to minimumContentSize). */
    int expandedHeight() const noexcept;
    /** The expanded stacks changed the rows' heights: lay the grid out again. */
    std::function<void()> onLayoutChanged;

    /** Copy loop / Paste loop on the selected cell (Cmd+C / Cmd+V). */
    void copySelectedLoop();
    void pasteToSelectedLoop();
    /** Show or hide a loop stack's members under its cell. */
    void setStackExpanded (int track, int scene, bool expand);
    bool isStackExpanded (int track, int scene) const { return expanded.count ({ track, scene }) != 0; }
    /** An open stack's members' drawer, in grid coordinates (empty if it is not open). */
    juce::Rectangle<int> stackDrawerArea (int track, int scene) const;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;
    void mouseDoubleClick (const juce::MouseEvent&) override;
    void paintOverChildren (juce::Graphics&) override;
    bool keyPressed (const juce::KeyPress&) override;

    bool isInterestedInFileDrag (const juce::StringArray& files) override;
    void fileDragMove (const juce::StringArray&, int x, int y) override;
    void fileDragExit (const juce::StringArray&) override;
    void filesDropped (const juce::StringArray& files, int x, int y) override;

    std::function<void (const juce::String&)> onError;
    std::function<void()> onProjectEdited;
    /** The project's undo holds the loop on (track, scene) as it is (MidiEditSession::keepOriginal). */
    std::function<bool (int track, int scene)> onKeepLoop;
    /** The open MIDI editor's visit, or null. */
    MidiEditSession* midiEdit() const;
    /** A clip / scene drag left the grid: the drag image, then each move / the end, with screen
        coordinates (`what` = {kind, track, scene}). onLoopDragMove returns whether the point is
        over a drop target; onLoopDragEnd's `drop` is false on Escape or a release outside. */
    std::function<void (const juce::Image&)> onLoopDragBegin;
    std::function<bool (const juce::var& what, juce::Point<int> screenPos)> onLoopDragMove;
    std::function<void (const juce::var& what, juce::Point<int> screenPos, bool drop)> onLoopDragEnd;
    /** Removes a track that holds no loops (else reports an error) and frees its slot. */
    void removeEmptyTrack (int track);
    /** The Loops pane's "Add audio track" button (the app's own add-track-routes check presses it). */
    juce::Button& addTrackButton() noexcept { return addAudio; }
    /** removeEmptyTrack: the track holds no loops, remove it (BoardController::removeTrack). */
    std::function<void (int)> onRemoveTrack;
    /** A track's header was dragged onto another track's row: move it to that slot. */
    std::function<void (int from, int to)> onMoveTrack;
    std::function<void (int)> onEditTrackVocals, onTrackVocalsChanged;   // open a track's vocal chain; VOX or its style changed
    std::function<void (int)> onEditTrackFx;
    std::function<void (int)> onDuplicateTrack;
    std::function<void (int)> onDeleteTrack;
    bool editingLoops() const { return merging || importsInFlight > 0 || regionWindow != nullptr || midiWindow != nullptr || importPool.getNumJobs() > 0; }
    std::function<void (SceneSwitch)> onSceneSwitchChanged;   // the scene menu changed it (saved in the settings)
    /** Show the engine's scene switch setting on the dropdown (call after Settings changed it). */
    void refreshSceneSwitch();
    std::function<void (int channel, bool stereo)> onTrackInputChosen;

private:
    struct Cell { int track = -1, scene = -1; bool valid() const { return track >= 0 && scene >= 0; } };
    struct StackStrip;
    struct Wave
    {
        uint32_t version = 0xffffffffu;
        std::array<float, SlotStatus::waveformBins> peaks {};
    };

    Cell cellAt (juce::Point<int> p) const;
    int sceneHeaderAt (juce::Point<int> p) const;
    juce::Rectangle<float> cellBounds (int t, int s) const;
    juce::Rectangle<float> sceneBounds (int s) const;
    float rowTop (int t) const;
    /** The stack mark at the top right of a loop stack's cell (click: expand / collapse). */
    juce::Rectangle<float> stackMarkBounds (int t, int s) const;
    /** The members' drawer under an expanded stack's cell. */
    juce::Rectangle<float> drawerBounds (int t, int s) const;
    void paintStackMembers (juce::Graphics&, const LoopStack&, juce::Rectangle<float> area);
    /** After a UI tick: flattened stacks reported, remixes started, member rows laid out. */
    void serviceStacks();
    void layoutStackStrips();
    /** Scroll the viewport the grid is in so an opened stack's drawer (and its cell, if both fit) is on screen. */
    void revealStack (int t, int s);
    void startRemix (int t, int s);
    /** A scene header dropped on a cell: a loop stack there (in its own column: the scene collapses). */
    void dropSceneOnCell (int scene, Cell target);
    void runSceneDrop (int scene, Cell target);
    void copyLoop (Cell c);
    void pasteLoop (Cell c);
    void memberEdited (int t, int s, int index, float volume, float pan, bool muted);
    void paintCell (juce::Graphics&, int t, int s, double now);
    void updateWave (int t, int s);
    void showCellMenu (Cell c);
    void showSceneMenu (int scene);
    void openRegionEditor (Cell c);
    /** `acceptedGaps`: what the player agreed to lose (MidiGap) of the loop as it was at `askedAt` (its
        revision); asked first when the loop holds more, or changed since. */
    void openMidiEditor (Cell c, uint8_t acceptedGaps = 0, uint64_t askedAt = 0);
    void renameDialog (const juce::String& title, const juce::String& current, std::function<void (juce::String)> apply);
    void post (Command::Type type, int t = 0, int s = 0);
    void setGridSize (int tracks, int scenes);
    bool rowIsEmpty (int t) const;
    bool columnIsEmpty (int s) const;
    /** Clear every loop of `scene` after a confirmation. */
    void clearScene (int scene);
    /** Copy every loop of `scene` (and its scene effects, its name + " 2") into the next empty scene. */
    void duplicateScene (int scene);
    /** Mix every loop of `scene` down to one (SceneMerge): `asNewScene` puts it in the next empty scene and
        leaves `scene` as it is, otherwise (after a confirmation) it replaces the scene's loops. The effects
        and the mix render on the import thread; the clip is installed back here. */
    void mergeScene (int scene, bool asNewScene);
    void runMerge (int scene, bool asNewScene);

    // guarded clip placement (never overwrite an occupied slot silently)
    enum class Occupancy { Empty, Occupied, Busy };
    Occupancy occupancy (int t, int s) const;
    void confirmReplace (const juce::String& question, std::function<void()> onReplace);
    void dropClip (Cell from, Cell to, bool copy);
    /** Decode on the import thread, then install on the message thread. */
    void importInBackground (Cell target, const juce::File& file);

    Engine& engine;
    ProjectInfo& project;
    std::array<std::unique_ptr<TrackHeader>, kMaxTracks> headers;
    std::array<std::array<Wave, kMaxScenes>, kMaxTracks> waves {};
    juce::TextButton addScene { "+ Scene" }, removeScene { "-Scene" };
    AddIconButton addAudio { TrackIcon::Audio, "Add audio track" }, addInstrument { TrackIcon::Instrument, "Add instrument track" };
    AddIconButton addClick { TrackIcon::Click, "Add click track" };
    ClickRow clickRow { engine, false };
    MenuButton sceneSwitchButton { "At end", MenuButton::Glyph::Chevron };
    int importsInFlight = 0;
    bool merging = false;   // a merge or a scene drop is rendering
    LoopStacks::Clipboard clipboard;   // Copy loop
    std::set<std::pair<int, int>> expanded;   // loop stacks shown with their members (view state)
    std::array<int, kMaxTracks> rowExtra {};  // height under each row for its expanded stacks
    std::map<std::pair<int, int>, std::vector<std::unique_ptr<StackStrip>>> strips;
    std::map<const LoopStack*, std::vector<std::array<float, SlotStatus::waveformBins>>> memberPeaks;
    static constexpr int kSubRow = 34, kDrawerWidth = 280;
    void showSceneSwitchMenu();
    void setSceneSwitch (SceneSwitch value);
    std::unique_ptr<juce::FileChooser> chooser;

    int numTracks = 0, numScenes = 0;   // numTracks: the last used slot + 1 (`slots`)
    TrackSlots slots;
    /** The used slot whose row is at y (the first / last beyond the ends). */
    int rowAt (int y) const;
    void dragRow (int track, juce::Point<int> position, bool ended);
    int rowDragFrom = -1, rowDragTo = -1;
    static constexpr int minHeaderWidth = 210, sceneRowHeight = 62, minCellWidth = 94, minCellHeight = 104;
    int headerWidth = minHeaderWidth;
    float cellW = 100, cellH = 100;

    Cell pressCell, dragTarget, fileDropTarget;
    bool dragging = false;
    int pressScene = -1;          // a scene header pressed (launches on release unless dragged out)
    bool sceneDrag = false;       // that header is being dragged over the grid (dragTarget = the cell under it)
    bool pressOnStackMark = false;  // the press was on a stack's mark: expand / collapse on release
    bool externalDrag = false;    // the press became a drag into another view (the SONG)
    bool leftViewport (const juce::MouseEvent&) const;
    /** Drag a clip cell (scene < 0 is not used) or a scene header (track < 0) to the SONG view. */
    void startExternalDrag (int track, int scene, juce::Rectangle<float> source);
    void endExternalDrag (juce::Point<int> screenPos, bool drop);
    juce::var externalWhat;
    juce::Point<int> externalPos;

    juce::ThreadPool importPool { 1 };   // file decoding / resampling, off the message thread
    std::unique_ptr<LoopRegionWindow> regionWindow;   // "Fix loop region" (one at a time, non-modal)
    std::unique_ptr<MidiEditWindow> midiWindow;       // "Edit MIDI" (one at a time, non-modal)
    std::pair<int, int> midiCell { -1, -1 };
};
} // namespace lm
