#pragma once

#include <set>

#include "Project.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace lm
{
/** Where lane `track` is once lane `from` has moved to `to` (SongModel::moveTrack). */
constexpr int movedLane (int track, int from, int to) noexcept
{
    if (track == from)
        return to;
    if (from < track && track <= to)
        return track - 1;
    return to <= track && track < from ? track + 1 : track;
}

/** The multitrack song on the message thread: what the SONG view shows and edits, kept in
    ProjectInfo::songItems (saved with the project) and published to the engine's SongPlayer
    after every change. Items copy loop audio when they are made (a loop's later overdubs do
    not change them). One undo history for song edits (Ctrl+Z in Song mode or while
    the SONG or EDIT view has focus). */
class SongModel
{
public:
    SongModel (Engine&, ProjectInfo&);

    const std::vector<SongItem>& items() const noexcept { return info.songItems; }
    const SongItem* find (int id) const noexcept;
    int64_t end() const noexcept;
    /** Where every file of the Stems folder ends (SongLayout::stemsLength); 0 without items. */
    int64_t stemsEnd() const noexcept;

    // ---- SONG tracks (ProjectInfo::songTracks, installed in the engine). Track edits are undo steps
    //      like item edits (removing a track also removes its items, in the same step).
    int numTracks() const noexcept { return (int) info.songTracks.size(); }
    /** The track's name ("Track N" when unnamed). */
    juce::String trackName (int track) const;
    /** Append a SONG track (its chain all off; it starts on the input of the last song track, else
        the live LOOPER track's) and select it. Returns its index, -1 at kMaxSongTracks. */
    int addTrack (const juce::String& name = {});
    /** Remove a track with its items (later tracks move up), the items of takes kept unread at
        open (ProjectInfo::unloadedSongTakes) included. False when `track` does not exist. */
    bool removeTrack (int track);
    /** Put lane `from` at `to`; the lanes between move over by one. A lane keeps its items, stacks,
        name, colour, sound, chain, settings, arm, captured scene and takes kept unread. One undo
        step. False, with a message, while a take records. */
    bool moveTrack (int from, int to);
    /** A new lane that plays built-in sound `presetIndex`: one undo step. Its index, or -1. */
    int addInstrumentTrack (int presetIndex);
    bool renameTrack (int track, const juce::String& name);
    /** -1 returns the track to its audio input. */
    bool setInstrumentPreset (int track, int presetIndex);
    /** Selection is independent of arming. With no arms Record uses the selected track. */
    int selectedTrack() const noexcept { return selected; }
    void selectTrack (int track);
    /** Live record enables. They follow their tracks through deletion and undo, and clear on load.
        One armed lane per input: arming a lane disarms every armed lane that shares its input (mono 2
        and stereo 1-2 do), and one instrument lane at a time, as they all play the same keys. A lane
        the player adds comes armed. A lane that comes back armed loses to one that is armed now. */
    uint32_t armedMask() const noexcept { return engine.songArmMask(); }
    bool isArmed (int track) const noexcept;
    bool toggleArm (int track);
    /** The player gave `track` another input (Engine::setSongTrackInput): if it is armed it stays
        armed, and an armed lane already on that input gives way. */
    void inputChanged (int track);
    bool startArmedRecording();

    /** Finished song recordings from the engine (Engine::pollSongRecording): each take becomes an item
        on its song track at its punch-in position (one undo step per punch). Call from the message timer.
        Starved / Cancelled / Located ends are reported through onMessage. */
    void serviceRecording();
    /** Take back just this track's take, only while the punch is still the last edit. */
    bool undoLastTake (int track);
    /** The next take that arrives for `track` is thrown away (a footswitch hold cancelled it). */
    void discardNextTake (int track);

    /** One bar at the current tempo / time signature, in samples (2 s when there is no tempo). */
    int64_t barSamples() const noexcept;
    /** One beat in samples. */
    int64_t beatSamples() const noexcept;
    /** Length of loop (track, scene) in samples (0: empty); of a scene: its longest loop. */
    int64_t clipLength (int track, int scene) const;
    int64_t sceneLength (int scene) const;
    /** The title an item copied from loop (track, scene) gets now (what dragging it shows). */
    juce::String sourceTitle (int track, int scene) const;
    /** `sample` snapped to the nearest bar line (or beat when `beats`). */
    int64_t snap (int64_t sample, bool beats = false) const noexcept;

    // ---- edits (each is one undo step unless inside begin/endGesture). They return false
    //      (and change nothing) when the input is unusable.
    /** Copy loop (track, scene) to SONG track `toTrack` at `start`; `length` 0 = one pass of the loop.
        The copy is printed through its LOOPER track's replay effects at its level (dry, with
        `missedPlugins` set, when that track has plugin inserts). A `toTrack` past the last SONG track
        adds tracks up to it. */
    int addClip (int track, int scene, int toTrack, int64_t start, int64_t length = 0, bool* missedPlugins = nullptr);
    /** The lane each LOOPER track's loop of `scene` goes to when the scene is copied as lanes (-1: it
        has none there, and gets no lane). Lanes from numTracks() on do not exist yet. */
    std::array<int, kMaxTracks> sceneLanes (int scene) const;
    /** Every loop of `scene` onto a SONG track of its own (sceneLanes: the one with the LOOPER track's
        name, else the one of the same number, else a new one named after it) at `start`, as
        long as the scene's longest loop, each printed like addClip. */
    std::vector<int> addScene (int scene, int64_t start, bool* missedPlugins = nullptr);
    /** Every loop of `scene` onto ONE track (`toTrack`) at `start` as a stack: each loop is a
        member item printed through its own track's replay effects (so the lane's rack leaves
        it alone), at its source track's level, pan and mute, as long as the scene's longest
        loop. One undo step. `missedPlugins`: a source track's replay plugins could not be
        printed (that loop came in dry). Returns the new ids. */
    std::vector<int> addSceneStack (int scene, int toTrack, int64_t start, bool* missedPlugins = nullptr);
    /** Add a copy of `item` (any track / start; its take is shared) under a fresh id: one undo
        step. Returns the id, 0 when the item has no audio. */
    int insert (SongItem item);
    /** Split item `sourceId` into stems: the source is muted (kept) and four items named Drums, Bass,
        Vocals, Other (`takes` in that order) join it in one stack on its track, with its start,
        length, offset, fades, reverse, gain, pan, scene, source track and printed flag. A source
        without a stack gets a new one; one already in a stack: the stems join that stack. One undo
        step. Returns the new ids (empty on bad input). */
    std::vector<int> addStems (int sourceId, const std::array<std::shared_ptr<const SongTake>, 4>& takes);
    /** Replace the item with the same id (move, trim, fades, gain, reverse...). */
    bool update (const SongItem&);
    bool remove (int id);
    /** A copy of item `id` at `start` on `track` (-1: the same track). `stack` -1 keeps the item's
        stack id, otherwise the copy joins that stack. Returns the new id. */
    int duplicate (int id, int64_t start, int track = -1, int stack = -1);
    /** A fresh stack id (for copies of a stack). */
    int newStackId() { return nextId(); }
    /** The ids of stack `stack`'s members, in song order (empty for 0 / unknown). */
    std::vector<int> stackMembers (int stack) const;
    /** Whether these items are passes of one loop recording, only one of them sounding. */
    bool isTakeStack (const std::vector<int>& ids) const;
    /** What Mute / Unmute on a selection would do: true if it would unmute. A take stack is
        muted only when none of its takes sounds; otherwise the first item decides. */
    bool selectionMuted (const std::vector<int>& ids) const;
    /** Mute or unmute a selection as one undo step. Unmuting a take stack brings back only the
        takes that sounded before, or else its longest (newest) one. */
    void toggleMuted (const std::vector<int>& ids);
    /** Copy a whole stack: its earliest member lands at `start` (members keep their offsets
        from each other), on `track` (-1: the same lane), as a new stack. One undo step.
        Returns the new ids. */
    std::vector<int> duplicateStack (int stack, int64_t start, int track = -1);
    /** Cut item `id` in two at timeline sample `at`. Returns the right half's id. */
    int split (int id, int64_t at);
    /** Swap item `id`'s audio for `take` (a bounce): one undo step, the old take comes back with
        undo. `bake`: the item's offset, fades, gain and reverse were rendered into `take`, so
        they reset; the item keeps its place and length. */
    bool replaceTake (int id, std::shared_ptr<const SongTake> take, bool bake = true);
    /** An edit of item `id`'s MIDI (docs/DESIGN.md "MIDI editing"): `take` is `midi` rendered, as long as
        the item's take. One undo step; undo brings back the old take and its MIDI. */
    bool replaceMidi (int id, std::shared_ptr<const MidiClip> midi, std::shared_ptr<const SongTake> take);
    /** Why item `id`'s MIDI cannot be edited, or empty. */
    juce::String midiEditBlocked (int id) const;
    /** Remove every item, those of takes kept unread at open included (their files are never
        deleted); one undo step. */
    void clear();
    /** The items on `track`, those of takes kept unread at open included. */
    int itemCount (int track) const;

    /** A drag: every update until endGesture is one undo step. */
    void beginGesture();
    void endGesture();

    bool canUndo() const noexcept { return ! undoStack.empty(); }
    bool canRedo() const noexcept { return ! redoStack.empty(); }
    bool undo();
    bool redo();

    /** The project changed underneath (load, new): forget the history, publish. */
    void projectLoaded();
    /** The device rate changed by `ratio` (new / old): rescale positions and takes (and the
        positions of the takes kept unread at open). */
    void rescale (double ratio);
    /** rescale for items outside the song (the clipboard). */
    static void rescaleItems (std::vector<SongItem>& items, double ratio);

    /** The looper's tracks changed places (places[t]: where track t is now): the undo steps' items
        follow, as the song's own did. Nothing else of the Multitrack changes. */
    void looperTracksMoved (const std::array<int, kMaxTracks>& places);

    /** Send the current items to the engine. */
    void publish();

    std::function<void (const juce::String&)> onMessage;   // a short status message (a toast)
    std::function<void()> onChanged;   // any change (the views repaint, the project is unsaved)
    /** More watchers of any change (the EDIT view). Returns an id for removeListener. */
    int addListener (std::function<void()>);
    void removeListener (int id);

private:
    std::set<int> heardBeforeMute;   // takes a Mute silenced; not saved
    /** One undo step: the items and, when the step changed the track list, the tracks as they were. */
    struct Snapshot
    {
        std::vector<SongItem> items;
        std::vector<SongTrackInfo> tracks;   // settings as they were when the step was recorded
        uint32_t arms;                       // restore only arms of tracks coming back
        int deletedTrack;                    // -1 when tracks were appended or unchanged
        int movedFrom, movedTo;              // the step moved this lane there (-1: moved none)
        juce::Array<juce::var> kept;         // ProjectInfo::unloadedSongTakes (a deep copy)
    };
    Snapshot snapshot (int deletedTrack = -1, int movedFrom = -1, int movedTo = -1);
    /** The step on the other side of `s`: what brings back the state before it is applied. */
    Snapshot opposite (const Snapshot& s) { return snapshot (s.deletedTrack, s.movedTo, s.movedFrom); }
    bool changesTracks (const Snapshot&) const;
    /** Back to `s`: the items always; the track list (names, chains, settings) only when its
        structure differs, so an item undo never undoes a fader move. */
    void restore (Snapshot&&);
    void remember (int deletedTrack = -1, int movedFrom = -1, int movedTo = -1);
    void changed();
    void notify();
    int nextId() { return info.songNextId++; }
    /** Make sure SONG track `track` exists (adds tracks up to it, named `hint` when given). */
    bool coverTrack (int track, const juce::String& hint = {});
    /** Write the engine's live settings of every SONG track into ProjectInfo (before the list changes). */
    void captureTracks();
    void setArms (uint32_t arms, uint32_t first);   // one per input: lanes in `first` win over the others
    void installTracks (bool renumbered = false);   // renumbered: the selected lane only changed its number
    struct Print
    {
        std::shared_ptr<SongTake> take;
        float gain = 1.0f;
        bool printed = false;
    };
    /** Loop (track, scene) as a take: through its replay effects when the track plays them, else a dry copy. */
    Print printLoop (int track, int scene, const ClipSnapshot&, bool& missedPlugins) const;
    /** The item is a copy of loop (track, scene): where from, and how that looked. */
    void noteSource (SongItem&, int track, int scene) const;
    /** Append a SONG track without selecting it (addTrack's settings rule). -1 at kMaxSongTracks. */
    int appendTrack (const juce::String& name);
    /** The loops that played during a take as one stack per scene activation on the scene's own
        SONG track. Called inside the take's undo gesture. Returns the first new item id (0: none). */
    int captureLoops (const SongRecording&);

    Engine& engine;
    ProjectInfo& info;
    std::vector<std::pair<int, std::function<void()>>> listeners;
    int nextListener = 1;
    std::vector<Snapshot> undoStack, redoStack;
    int gestureDepth = 0;
    int selected = 0;
    uint32_t discardTracks = 0;
    bool discardPreviousProject = false;
    struct LastTake
    {
        std::array<int, kMaxSongTracks> itemIds {};
        size_t depth = 0;
        bool multitrack = false;
    } lastTake;
    static constexpr size_t kMaxUndo = 200;
};

/** Copied song items with the rate they are at: a paste after a rate change rescales them first
    (the song's own items were rescaled when it happened). */
struct SongClipboard
{
    std::vector<SongItem> items;
    double rate = 0.0;   // Engine::clipRate when they were copied
    bool empty() const noexcept { return items.empty(); }
    /** The items at `clipRate`. */
    std::vector<SongItem>& at (double clipRate);
};

namespace SongNames
{
    /** The track's name ("Track 3" when unnamed), and an item's: its clip name, else track and
        scene, else the track's name. One rule for the SONG and EDIT views. */
    juce::String track (const ProjectInfo&, int track);
    /** SONG track `st`'s name ("Track N" when unnamed). */
    juce::String songTrack (const ProjectInfo&, int st);
    juce::String item (const ProjectInfo&, const SongItem&);
}

namespace SongIO
{
    /** Save: every take to a new uniquely named WAV under audio/ (added to `written` and
        `referenced`), the items as JSON, and the takes that could not be read at open
        (ProjectInfo::unloadedSongTakes) as they were. Returns void on a write error (`error` set). */
    juce::var save (const ProjectInfo&, const juce::File& audioDir, const juce::String& stamp, double sampleRate,
                    ProjectIO::SaveJob& job);
    /** A take kept unread at open (ProjectInfo::unloadedSongTakes) that an item still plays:
        save() writes it back. One without items is not written, but ProjectIO::save never
        deletes its file (an undo can bring its items back). */
    bool keptInUse (const juce::var& kept);
    /** Load the song saved by save(); takes are resampled by `rate` / their saved rate. A take
        that cannot be read goes, with its items, into ProjectInfo::unloadedSongTakes, and
        `problems` says on which SONG track and where its items are (they are not drawn). */
    void load (ProjectInfo&, const juce::var& song, const juce::File& folder, double rate, double savedRate,
               juce::StringArray& problems);
    /** The audio files a saved song refers to (for the save's cleanup). */
    void referencedFiles (const juce::var& song, juce::StringArray& out);
}
} // namespace lm
