#pragma once

#include "Project.h"

#include <array>
#include <functional>
#include <memory>
#include <vector>

namespace lm
{
/** The multitrack song on the message thread: what the SONG view shows and edits, kept in
    ProjectInfo::songItems (saved with the project) and published to the engine's SongPlayer
    after every change. Items copy loop audio when they are made (a loop's later overdubs do
    not change them). One undo history for song edits (Ctrl+Z while the SONG or EDIT view has
    focus). */
class SongModel
{
public:
    SongModel (Engine&, ProjectInfo&);

    const std::vector<SongItem>& items() const noexcept { return info.songItems; }
    const SongItem* find (int id) const noexcept;
    int64_t end() const noexcept;

    /** One bar at the current tempo / time signature, in samples (2 s when there is no tempo). */
    int64_t barSamples() const noexcept;
    /** One beat in samples. */
    int64_t beatSamples() const noexcept;
    /** Length of loop (track, scene) in samples (0: empty); of a scene: its longest loop. */
    int64_t clipLength (int track, int scene) const;
    int64_t sceneLength (int scene) const;
    /** `sample` snapped to the nearest bar line (or beat when `beats`). */
    int64_t snap (int64_t sample, bool beats = false) const noexcept;

    // ---- edits (each is one undo step unless inside begin/endGesture). They return false
    //      (and change nothing) when the input is unusable.
    /** Copy loop (track, scene) to `toTrack` at `start`; `length` 0 = one pass of the loop. */
    int addClip (int track, int scene, int toTrack, int64_t start, int64_t length = 0);
    /** Every loop of `scene` onto its own track at `start`, as long as the scene's longest loop. */
    std::vector<int> addScene (int scene, int64_t start);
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
    void clear();

    /** A drag: every update until endGesture is one undo step. */
    void beginGesture();
    void endGesture();

    bool canUndo() const noexcept { return ! undoStack.empty(); }
    bool canRedo() const noexcept { return ! redoStack.empty(); }
    bool undo();
    bool redo();

    /** The project changed underneath (load, new): forget the history, publish. */
    void projectLoaded();
    /** The device rate changed by `ratio` (new / old): rescale positions and takes. */
    void rescale (double ratio);

    /** Send the current items to the engine. */
    void publish();

    std::function<void()> onChanged;   // any change (the views repaint, the project is unsaved)
    /** More watchers of any change (the EDIT view). Returns an id for removeListener. */
    int addListener (std::function<void()>);
    void removeListener (int id);

private:
    void remember();
    void changed();
    void notify();
    int nextId() { return info.songNextId++; }

    Engine& engine;
    ProjectInfo& info;
    std::vector<std::pair<int, std::function<void()>>> listeners;
    int nextListener = 1;
    std::vector<std::vector<SongItem>> undoStack, redoStack;
    int gestureDepth = 0;
    static constexpr size_t kMaxUndo = 200;
};

namespace SongNames
{
    /** The track's name ("Track 3" when unnamed), and an item's: its clip name, else track and
        scene, else the track's name. One rule for the SONG and EDIT views. */
    juce::String track (const ProjectInfo&, int track);
    juce::String item (const ProjectInfo&, const SongItem&);
}

namespace SongIO
{
    /** Save: every take to a new uniquely named WAV under audio/ (added to `written` and
        `referenced`), the items as JSON. Returns void on a write error (`error` set). */
    juce::var save (const ProjectInfo&, const juce::File& audioDir, const juce::String& stamp, double sampleRate,
                    juce::Array<juce::File>& written, juce::StringArray& referenced, juce::String& error);
    /** Load the song saved by save(); takes are resampled by `rate` / their saved rate. */
    void load (ProjectInfo&, const juce::var& song, const juce::File& folder, double rate, double savedRate,
               juce::StringArray& problems);
    /** The audio files a saved song refers to (for the save's cleanup). */
    void referencedFiles (const juce::var& song, juce::StringArray& out);
}
} // namespace lm
