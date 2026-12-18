#pragma once

#include "MidiClip.h"
#include "Project.h"

#include <memory>
#include <vector>

namespace lm
{
/** The MIDI of the instrument take a LOOPER cell holds (docs/DESIGN.md "MIDI editing"). It is bound
    to the clip by ClipBuffer::midiTag the way a LoopStack is bound by its stackTag: copies of the
    clip (copy, move, duplicate) take a copy of it, a clip whose audio was changed some other way
    (a region fix, an import, a paste of audio) loses it. Double length doubles the notes, halve
    keeps the first half, a sample-rate conversion scales them. */
struct LoopMidi
{
    MidiClip clip;                 // starts folded into the loop once its length is known
    MidiRecorder recorder;         // the take and its overdubs as they are played
    uint32_t tag = 0;              // ClipBuffer::midiTag of the clip it belongs to
    uint32_t pendingTag = 0;       // a clip posted to the engine (an edit's render, a restored or
    uint32_t pendingBlock = 0;     // opened loop), not in the slot yet: pendingClip becomes the
    std::shared_ptr<const MidiClip> pendingClip;   // cell's once it is
    bool pendingFresh = false;     // pendingBlock starts at the next service (restoreLoop)
    bool restoring = false;        // the pending clip is a restored loop, not an edit
    int64_t lengthSeen = 0;        // the loop length the notes are on (0: the take still records)
    double exactSeen = 0.0;
    double rateSeen = 0.0;         // the clip rate lengthSeen is at (a change is a conversion)
    int layers = 1;                // the slot's layer count (an undone overdub's notes are hidden)
    int otherSoundLayer = 0;       // the first overdub played on another sound than the take (0: none)
    juce::String otherSoundName;
};

namespace MidiTakes
{
    /** A fresh nonzero tag for a clip the model installs (high bit clear). */
    uint32_t newTag();

    /** Message thread: the engine's capture events into the cells (LOOPER) and into
        ProjectInfo::songMidiPending (Multitrack). SongModel::serviceRecording calls it first. */
    void drain (Engine&, ProjectInfo&);

    /** Message thread, every UI tick: drain(), then each cell against its slot: binds an edit's
        posted render, follows length changes, lets copies of the clip take a copy, drops what no
        clip holds any more. */
    void service (Engine&, ProjectInfo&);

    /** The MIDI of the loop on (track, scene) as it sounds now: notes of the layers it plays, keys
        still down ending at the loop end. Null when it has none (an audio take, an older project).
        While an overdub played on another sound than the take is one of them, it names no built-in
        instrument (MidiClip::renderable is false): one preset cannot render it again. */
    std::shared_ptr<MidiClip> loopClip (const Engine&, const ProjectInfo&, int track, int scene);

    /** Why (track, scene) cannot take an edit now, or empty: it must be a playing or stopped loop
        with MIDI, not recording, overdubbing or waiting for an earlier edit. */
    juce::String loopEditBlocked (const Engine&, const ProjectInfo&, int track, int scene);

    /** Message thread: swap `left` / `right` (`edited` rendered at the engine's clip rate, as long
        as the clip) into (track, scene); the cell takes `edited` once the engine has the audio. */
    bool installLoop (Engine&, ProjectInfo&, int track, int scene, std::shared_ptr<const MidiClip> edited,
                      const std::vector<float>& left, const std::vector<float>& right, juce::String& error);

    /** render + installLoop on the calling thread (tests; the editor renders on a worker). */
    bool applyLoop (Engine&, ProjectInfo&, int track, int scene, const MidiClip& edited, juce::String& error);

    /** A cell's MIDI as a project saves it ("midi" beside a clip); void when none. */
    juce::var saveLoop (const Engine&, const ProjectInfo&, int track, int scene);
    /** A loaded clip's "midi": installed with `tag` (Engine::installClip's midiTag), bound by service. */
    void loadLoop (ProjectInfo&, int track, int scene, const juce::var& midi, uint32_t tag, double ratio);
    /** A cell's MIDI kept in a project state (undo) or a clipboard, for the clip just posted with
        `tag`: kept until the slot holds that clip (however many UI ticks come first), then bound.
        Dropped if the engine never takes the clip. */
    void restoreLoop (ProjectInfo&, int track, int scene, std::shared_ptr<const MidiClip>, uint32_t tag);

    /** The MIDI that Multitrack take `r` captured on `[offset, offset + length)` of its timeline (a pass
        of a loop-region take), on that pass's own axis. Null when the song track played no instrument. */
    std::shared_ptr<MidiClip> songTake (const Engine&, const ProjectInfo&, const SongRecording& r,
                                        int64_t offset, int64_t length);
    /** Drop what was kept for the take `serial` (every track of it delivered). */
    void forgetSong (ProjectInfo&, uint32_t serial);
}
} // namespace lm
