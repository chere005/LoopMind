#pragma once

#include "Project.h"
#include "SceneMerge.h"
#include "MidiClip.h"

#include <map>
#include <memory>
#include <vector>

namespace lm
{
/** One loop inside a loop stack: its audio as its track played it (printed through its Playback FX
    in the scene if it had some, layers averaged; SceneMerge::printSource), and its own level,
    pan and mute in the stack. */
struct LoopStackMember
{
    juce::String name;                 // the source track's name when the stack was made
    int sourceTrack = -1;
    std::shared_ptr<const std::vector<std::vector<float>>> audio;   // 1 or 2 channels, `length` samples, never changed
    int64_t length = 0;
    double exactLength = 0.0;          // its loop period (repeats on it inside the stack)
    float volume = 1.0f;               // track-law gain (VolumeLaw), starts at its track's fader
    float pan = 0.0f;                  // -1 .. 1, starts at its track's pan
    bool muted = false;                // starts muted when its track was muted or soloed out
};

/** A scene folded into one loop cell (docs/DESIGN.md "Loop stacks"). The cell's clip is the stack's
    mix, made like SceneMerge's: each member at its level and pan relative to the gains the target
    track had when the stack was made (`refLeft` / `refRight`), summed, as long as the longest
    member. A member edit renders a new mix off the audio thread and swaps it in with
    Engine::fadeSwapClip. */
struct LoopStack
{
    std::vector<LoopStackMember> members;
    float refLeft = 1.0f, refRight = 1.0f;
    int64_t length = 0;                // the mix (the clip)
    double exactLength = 0.0;
    int sourceScene = -1;
    /** The saved "stack" value of a stack with a layer file that could not be read (void: a stack that
        was). It plays and edits as one loop and has no `members`, follows its clip like any stack, and is
        written back as it was: its layers are there again once every file can be read. */
    juce::var unread;

    // ---- the binding to the engine (message thread; not saved)
    uint32_t tag = 0;                  // ClipBuffer::stackTag of the mix the slot holds (0: not seen yet)
    uint32_t pendingTag = 0;           // a mix posted to the engine, not in the slot yet
    uint32_t pendingBlock = 0;         // TransportStatus::blocksProcessed when it was posted
    uint64_t revision = 0;             // member settings; bumped by every edit
    uint64_t mixedRevision = 0;        // the settings the slot's mix was made from
    uint64_t pendingRevision = 0;
    bool rendering = false;            // a remix is being rendered

    /** A copy with the same members and settings and no binding (the copy's own mix binds it). */
    std::shared_ptr<LoopStack> clone() const;
    bool needsRemix() const noexcept { return tag != 0 && pendingTag == 0 && ! rendering && revision != mixedRevision; }
};

namespace LoopStacks
{
    /** A fresh nonzero tag for a mix. */
    uint32_t newTag();

    /** A member's left / right gain in the mix (0 when muted). */
    void memberGains (const LoopStack&, const LoopStackMember&, float& left, float& right);

    /** Any thread: the stack's mix, `stack.length` samples per channel. */
    void renderMix (const LoopStack&, std::vector<float>& left, std::vector<float>& right);

    /** The live stack on (track, scene): bound to the clip the slot holds. Null otherwise. */
    LoopStack* find (const ProjectInfo&, int track, int scene);
    /** The same, also when its layers could not be read (LoopStack::unread): for what saves, copies
        or moves a loop with all it holds. */
    LoopStack* findAny (const ProjectInfo&, int track, int scene);

    /** Any clip of the grid that is a stack's untouched mix: a copy of that stack (LoopStack::clone, with
        the settings this mix was made from), also when service has not bound the mix, or given a copy
        of the clip its own stack, yet. Null: a plain loop. */
    std::shared_ptr<LoopStack> heldBy (const ProjectInfo&, int track, int scene, const ClipSnapshot&);

    /** The stack at another sample rate, for its mix of `length` samples there (`exactLength`: its period):
        each member goes the way of a loop (ProjectIO::rescaledLength), an unread one keeps its description.
        `done`: the members converted so far, by their old audio (copies of a stack share it). */
    using ConvertedMembers = std::map<std::pair<const void*, int64_t>, std::shared_ptr<const std::vector<std::vector<float>>>>;
    std::shared_ptr<LoopStack> rescaled (const LoopStack&, int64_t length, double exactLength, int64_t oldMaster,
                                         int64_t newMaster, double ratio, ConvertedMembers& done);

    // ---- a scene dropped on a loop cell
    struct SceneDrop
    {
        std::unique_ptr<SceneMerge::Prepared> prepared;
        int track = 0, scene = 0;       // where the stack goes
        bool inPlace = false;           // the scene's own column: its loops become the stack
        juce::String name;              // the clip name (the scene's)
        std::vector<juce::String> memberNames;
        std::shared_ptr<LoopStack> stack;   // render()'s result
        std::vector<float> left, right;     // its mix
    };

    /** Message thread. Null with `error` when the scene has no loops, a take is still running in it,
        or the destination is recording. */
    std::unique_ptr<SceneDrop> prepareDrop (Engine&, const ProjectInfo&, int sourceScene, int track, int scene,
                                            juce::String& error);
    /** Any thread: the members' prints and the mix. */
    void renderDrop (SceneDrop&);
    /** Message thread: installs the mix (and, in place, clears the scene's other loops). */
    bool commitDrop (Engine&, ProjectInfo&, SceneDrop&, juce::String& error);
    /** All three on the calling thread (tests, previews). */
    bool dropScene (Engine&, ProjectInfo&, int sourceScene, int track, int scene, juce::String& error);

    // ---- members
    /** Set member `index` of the stack on (track, scene); the mix follows (service / remixNow). */
    bool setMember (ProjectInfo&, int track, int scene, int index, float volume, float pan, bool muted);

    /** Message thread: render the stack's mix now and swap it in (tests; the grid renders on a worker). */
    bool remixNow (Engine&, ProjectInfo&, int track, int scene);
    /** Message thread: swap a rendered mix of `stack` (made from `revision`) into its slot. */
    bool installRemix (Engine&, ProjectInfo&, int track, int scene, const std::shared_ptr<LoopStack>& stack,
                       uint64_t revision, const std::vector<float>& left, const std::vector<float>& right);

    /** Message thread, every UI tick (and after loads in tests): binds posted mixes, lets copies of a
        stack's clip (copy, move, duplicate) take a copy of the stack, drops a stack whose clip was
        cleared, and flattens one whose audio was changed (overdub, region fix, double / halve): it
        stays as a plain loop. `flattened` (optional) gets those cells. It also settles grid moves
        (ProjectInfo::pendingMoves): a source the engine cleared loses its name; one the engine kept
        (it changed before the clear reached it) keeps it, and goes in `keptMoves` (optional): that
        move became a copy. */
    void service (const Engine&, ProjectInfo&, std::vector<std::pair<int, int>>* flattened = nullptr,
                  std::vector<std::pair<int, int>>* keptMoves = nullptr);

    // ---- Copy loop / Paste loop
    struct Clipboard
    {
        std::vector<std::vector<float>> audio;
        double rate = 0.0;   // Engine::clipRate when it was copied
        int64_t length = 0;
        double exactLength = 0.0;
        int layers = 1;
        std::shared_ptr<LoopStack> stack;
        std::shared_ptr<const MidiClip> midi;   // an instrument take's MIDI (pasted with it)
        juce::String name;
        bool empty() const noexcept { return length <= 0; }
    };
    /** Message thread: an independent copy of the loop on (track, scene). */
    bool copyLoop (const Engine&, const ProjectInfo&, int track, int scene, Clipboard&, juce::String& error);
    /** Message thread: install the copy on (track, scene) (replacing what is there). */
    bool pasteLoop (Engine&, ProjectInfo&, const Clipboard&, int track, int scene, juce::String& error);
    /** Message thread: the grid's drag of the loop on (fromTrack, fromScene) onto (toTrack, toScene),
        a copy or a move. A move clears the source only after the copy is installed, and only if it is
        still what was copied (Engine::clearMovedClip); its name leaves the source once the engine has cleared it (service).
        A stack follows its clip (service). A move never loses stack members: a stack not bound to
        its clip yet is copied and stays where it was. `note` (optional) gets what the user
        should know when a move became a copy. */
    bool dropLoop (Engine&, ProjectInfo&, int fromTrack, int fromScene, int toTrack, int toScene, bool copy,
                   juce::String& error, juce::String* note = nullptr);
    /** The cell menu's Duplicate: a drag-copy onto the next empty scene of the track. That scene, or -1. */
    int duplicateLoop (Engine&, ProjectInfo&, int track, int scene, juce::String& error);

    // ---- project file
    /** The "stack" value of a saved clip; member WAVs are written next to the clips. */
    juce::var save (const LoopStack&, const juce::File& audioDir, const juce::String& baseName, double sampleRate,
                    ProjectIO::SaveJob& job);
    /** A saved "stack" value: the members' audio read at `rate` (resampled from `savedRate`, or the
        value's own "sampleRate"). Null (with `error`) when any member cannot be read: the clip then
        loads as a plain loop, with keepUnread. */
    std::shared_ptr<LoopStack> load (const juce::var&, const juce::File& folder, double rate, double savedRate,
                                     int64_t length, double exactLength, juce::String& error);
    /** The stack of a clip whose saved "stack" value could not be loaded (LoopStack::unread). Null when
        the value names no members. */
    std::shared_ptr<LoopStack> keepUnread (const juce::var&, double savedRate, int64_t length, double exactLength);
    /** The member files a saved "stack" value names. */
    void referencedFiles (const juce::var&, juce::StringArray& files);
}
} // namespace lm
