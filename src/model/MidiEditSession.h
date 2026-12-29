#pragma once

#include "MidiClip.h"

#include <functional>
#include <memory>
#include <thread>
#include <vector>

namespace lm
{
class Engine;
struct ProjectInfo;
class SongModel;

/** What a MIDI editor edits: a LOOPER cell's take or a Multitrack item's (docs/DESIGN.md "MIDI editing"). */
struct MidiEditTarget
{
    juce::String title;                                    // "Keys / Scene 1"
    MidiGrid grid;
    double rate = 48000.0;                                 // the clip rate the take renders at
    std::function<void (MidiEditTarget&)> measure;         // sets `rate` and the grid's beats as they are now
    std::function<std::shared_ptr<MidiClip>()> load;       // the MIDI as it is now (null: gone)
    std::function<juce::String()> blocked;                 // why an edit cannot be applied now (empty: it can)
    std::function<uint64_t()> revision;                    // changes whenever the MIDI changes
    /** Message thread: put `audio` with its notes in place. */
    std::function<bool (std::shared_ptr<const MidiAudio> audio, juce::String& error)> apply;
    std::function<int64_t()> playhead;                     // the clip sample playing now, or -1

    // a loop only: its audio reaches it a few blocks after apply()
    std::function<bool()> applying;                        // it has not reached the take yet
    enum class Landing { Refused, Landed, Changed };       // Changed: it landed, and something was played on it since
    std::function<Landing()> landed;                       // what became of the last apply()
    // a loop only: it is recorded again with the sound its track has now (a Multitrack item: with its own)
    std::function<std::shared_ptr<MidiRender::Sound> (const std::shared_ptr<MidiRender::Sound>& previous, juce::String& error)> sound;
    std::function<juce::String()> soundProblem;            // why there is no such sound (cheap: asked twice a second)
    std::function<std::shared_ptr<const MidiAudio>()> audio;   // what it is now, to put back exactly

    bool isLoop() const noexcept { return sound != nullptr; }

    /** A LOOPER cell; empty `error` and a target when it can be opened. */
    static std::unique_ptr<MidiEditTarget> forLoop (Engine&, ProjectInfo&, int track, int scene, juce::String& error);
    /** A Multitrack item. */
    static std::unique_ptr<MidiEditTarget> forSongItem (Engine&, SongModel&, int itemId, juce::String& error);
};

/** What the player is asked before a loop with these MidiGap bits is edited. */
juce::String midiGapQuestion (uint8_t gaps);

/** An editor's visit to one take, without its window: the notes, their undo, the render of each edit on a
    worker thread and its way into the take. Every edit of a loop records it again; the first one keeps the
    loop's audio, and an undo puts that back sample for sample. Message thread; tick() is called by a timer. */
class MidiEditSession
{
public:
    static constexpr double kRenderDelayMs = 120.0;   // an edit settles before it is rendered
    static constexpr int kMaxRefusals = 5;

    /** `acceptedGaps`: the MidiGap bits the player has agreed to lose. */
    explicit MidiEditSession (std::unique_ptr<MidiEditTarget>, uint8_t acceptedGaps = 0, size_t maxAudioBytes = MidiHistory::kMaxBytes);
    ~MidiEditSession();

    MidiEditTarget& target() noexcept { return *take; }
    const MidiEditTarget& target() const noexcept { return *take; }
    /** The notes as they are being edited. After a finished change call edited() with what they were. */
    MidiClip clip;
    void edited (const MidiClip& before);
    void undo();
    void redo();
    bool canUndo() const noexcept;
    bool canRedo() const noexcept;
    /** The notes can be changed now (status() says why not). */
    bool editable() const noexcept { return loaded && readOnly.isEmpty(); }

    /** `now`: milliseconds. `dragging`: the notes are in the middle of a change. */
    void tick (double now, bool dragging);
    /** The player's own Close, and nothing else: closes once the last edit is in the take, or can not get
        there. An edit that waits (a stopped device, keepOriginal) keeps the window open, which says so;
        asked again, it closes without it. */
    void requestClose();
    /** Another take is to be opened: closes once every edit is in this one. It never leaves one out,
        however often it is asked; a further change of the notes takes the request back. */
    void requestCloseWhenIn();
    /** For the player who asked for another take: whose edit is not in yet, and why. */
    juce::String waitingNote() const { return take->title + ": the last edit is not in yet. " + text; }
    bool closed() const noexcept { return finished; }
    bool closing() const noexcept { return closeRequested; }

    /** Notes on screen that the take does not play yet: a save would not have them in its audio. Not when
        the player has agreed to go on without exactly these (leaveOut). */
    bool editPending() const noexcept;
    /** They can still get there without the player. */
    bool editOnItsWay() const { return binding || moved || canApply(); }
    void leaveOut();

    enum class Tone { Quiet, Good, Warning, Error };
    const juce::String& status() const noexcept { return text; }
    Tone statusTone() const noexcept { return tone; }

    std::function<void()> onReload;    // `clip` is another one
    std::function<void()> onApplied;   // the project changed (unsaved)
    /** Asked before the first edit replaces the take's audio: the project's undo holds the take as it is
        now. While it cannot (another loop records) the edit waits. */
    std::function<bool()> keepOriginal;

private:
    struct Job
    {
        MidiClip clip;
        std::shared_ptr<MidiRender::Sound> sound;   // null: the clip's own instrument
        double rate = 0.0;
        uint64_t id = 0;
        std::vector<float> left, right;
        juce::String error;
        bool ok = false;
        std::atomic<bool> done { false }, stop { false };
        std::thread thread;
    };

    void reload (const juce::String& why);
    void collect();
    void dropJob();
    void settle (double now);
    void checkSound (double now);
    void advance (double now);
    void startRender (uint64_t id);
    void install (std::shared_ptr<const MidiAudio>, uint64_t id, double now);
    void inPlace();
    void refused (const juce::String& why, double now);
    bool canApply() const;
    bool notIn() const noexcept { return loaded && (binding || history.present() != applied); }
    bool mayClose() const { return closeRequested && ! canApply() && (closeByPlayer || ! notIn()); }
    void changed();
    void say (const juce::String&, Tone);
    void sayIdle();

    std::unique_ptr<MidiEditTarget> take;
    uint8_t accepted;                    // the gaps the player agreed to lose, of the take as it is now
    bool gapBlocked = false;             // audio its notes do not describe came in while this was open
    MidiHistory history;
    juce::String readOnly, soundWas;     // why the notes are read-only; soundProblem as last seen
    juce::String idle;                   // what the status says when nothing happens
    juce::String present;                // the take was played on another instrument than an edit is
    juce::String text;
    Tone tone = Tone::Quiet;
    bool loaded = false, closeRequested = false, closeByPlayer = false, finished = false, moved = false;
    bool binding = false, stuck = false, busy = false;
    uint64_t baseline = 0;               // the take's revision the notes were read at
    uint64_t first = 0, applied = 0;     // the history states the visit started from and the take plays
    uint64_t failed = 0;                 // the state that could not be rendered (0: none)
    uint64_t pendingId = 0;
    uint64_t heldBack = 0;               // the state the player was told waits (a stopped device, keepOriginal)
    uint64_t left = 0;                   // the state the player goes on without (leaveOut; 0: none)
    bool originalKept = false, waitsForUndo = false;
    std::shared_ptr<const MidiAudio> pending, ready;
    uint64_t readyId = 0;
    int refusals = 0;
    double due = 0.0, retryAt = 0.0, bindingSince = 0.0, soundAt = 0.0;
    std::unique_ptr<Job> job;
    std::shared_ptr<MidiRender::Sound> sound;   // the last one: its plugin instances play the next edit too

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiEditSession)
};
} // namespace lm
