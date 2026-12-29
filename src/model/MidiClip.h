#pragma once

#include "../engine/FxInserts.h"
#include "../engine/MixerFx.h"
#include "../instruments/Instrument.h"
#include "../midi/MidiControllerState.h"
#include "../midi/MidiGaps.h"

#include <juce_core/juce_core.h>
#include <array>
#include <atomic>
#include <climits>
#include <cstdint>
#include <memory>
#include <vector>

namespace lm
{
/** One note of a recorded instrument take (docs/DESIGN.md "MIDI editing"). Times are samples at
    the clip rate: a loop's from its phase 0 (start in [0, length); a note may ring past the loop
    end, into the next pass), a Multitrack take's from its first sample. */
struct MidiNote
{
    uint32_t id = 0;        // stable inside its clip (the editor's selection)
    int64_t start = 0;
    int64_t length = 0;     // 0 while the key is still held during a take
    uint8_t pitch = 60;
    uint8_t velocity = 100; // 1..127
    uint8_t channel = 0;
    int layer = 1;          // the loop layer that recorded it: 1 = the take, 2.. = overdubs

    int64_t end() const noexcept { return start + length; }
};

/** Any other performance message the take recorded (sustain, mod wheel, pitch bend, aftertouch). */
struct MidiControl
{
    int64_t at = 0;
    std::array<uint8_t, 3> data {};
    uint8_t size = 0;
    int layer = 1;
};

/** The MIDI of one instrument take: what was played, and what it was played on. The audio is the
    recording, with the effects and the knob moves it was played with; an edit records it again from
    these notes (MidiRender): a loop's with the sound its track has now, a Multitrack take's with this
    instrument, macros and trim. */
struct MidiClip
{
    std::vector<MidiNote> notes;          // by start, then pitch
    std::vector<MidiControl> controls;    // by time
    int64_t length = 0;                   // a loop's clip length / a Multitrack take's length
    double exactLength = 0.0;             // a loop's period when fractional (0: length)
    bool cyclic = false;                  // a loop: what rings past its end plays over its start
    juce::String instrument;              // built-in preset id; empty: a plugin (not rendered here)
    juce::String instrumentName;          // for the editor ("Concert Grand", a plugin's name)
    std::array<float, kInstrumentMacros> macros {};
    float trim = 1.0f;                    // the track's input trim it was recorded at (linear)
    bool early = false;                   // its notes lie ahead of their sound by its plugin's latency (a take from before
                                          // project format 4 whose plugin was not there when it was opened)
    uint8_t gaps = 0;                     // MidiGap bits: what the audio holds that the notes do not
    uint32_t nextId = 1;

    double period() const noexcept { return exactLength > 0.0 ? exactLength : (double) length; }
    /** It names the built-in instrument it was played on (a Multitrack take can be edited). */
    bool renderable() const noexcept { return length > 0 && InstrumentPresets::indexOf (instrument.toRawUTF8()) >= 0; }
    MidiNote* find (uint32_t id) noexcept;
    const MidiNote* find (uint32_t id) const noexcept;
    /** Adds `n` under a fresh id (returned) and keeps the order. */
    uint32_t add (MidiNote n);
    void sort();
    /** Only what the loop's `layers` layers recorded (an overdub undone in the engine is hidden). */
    MidiClip visible (int layers) const;
    /** Every note on layer 1 (an edit's render replaced the layers with one sound). */
    void flatten();
    /** Times scaled by `ratio` (a sample-rate change). */
    void rescale (double ratio);
    /** Every note and controller `by` samples later. On a loop a note that passes the end comes round to the
        start; a controller past it stays there, as one recorded after the end does. */
    void shift (int64_t by);
    /** Notes still held (length 0) end at `at` (time on the clip's own axis: a loop's linear take time is
        not folded here). */
    void closeHeld (int64_t at);
};

/** A time on a loop of `period` samples folded into [0, period). */
int64_t foldLoopTime (int64_t at, double period) noexcept;

/** The editor's grid: beats of `beat` samples from `origin` (a bar is `beatsPerBar` beats). */
struct MidiGrid
{
    double beat = 24000.0;
    int beatsPerBar = 4;
    double origin = 0.0;
    /** Divisions of a beat the editor snaps to (4: sixteenths in 4/4). */
    int division = 4;
    double step() const noexcept { return beat / std::max (1, division); }
    /** `t` on the nearest step. */
    int64_t snap (double t) const noexcept;
};

/** Edits on a clip. Each works on notes by id and returns false when nothing changed. A loop keeps
    every start inside [0, length) (moved past an end it wraps); a Multitrack take clamps. */
namespace MidiEdit
{
    constexpr int64_t kMinLength = 16;   // samples
    uint32_t addNote (MidiClip&, int64_t start, int64_t length, int pitch, int velocity);
    bool remove (MidiClip&, const std::vector<uint32_t>& ids);
    /** Moves by `dt` samples and `dPitch` semitones (the group keeps its shape: the pitch shift is
        limited so no note leaves 0..127). */
    bool move (MidiClip&, const std::vector<uint32_t>& ids, int64_t dt, int dPitch);
    /** Changes every length by `dLength` (at least kMinLength). */
    bool resize (MidiClip&, const std::vector<uint32_t>& ids, int64_t dLength);
    bool setLength (MidiClip&, const std::vector<uint32_t>& ids, int64_t length);
    bool setVelocity (MidiClip&, const std::vector<uint32_t>& ids, int velocity);
    bool changeVelocity (MidiClip&, const std::vector<uint32_t>& ids, int delta);
    /** Starts to the nearest grid step; `ends`: lengths to whole steps too (at least one). */
    bool quantize (MidiClip&, const std::vector<uint32_t>& ids, const MidiGrid&, bool ends);
    std::vector<uint32_t> allIds (const MidiClip&);
}

/** A loop's audio with the notes that go with it (its `gaps` too). */
struct MidiAudio
{
    std::vector<std::vector<float>> channels;
    MidiClip clip;
    size_t bytes() const noexcept;
};

/** Undo / redo of an editor visit: the clip before each edit, and the audio of every state that has
    sounded, so that a step back puts exactly that audio back (what the notes do not hold with it).
    The state the visit started from is never dropped. */
class MidiHistory
{
public:
    static constexpr size_t kMaxSteps = 200;
    static constexpr size_t kMaxBytes = (size_t) 512 << 20;
    explicit MidiHistory (size_t maxAudioBytes = kMaxBytes) : maxBytes (maxAudioBytes) {}
    /** Call before an edit with the clip as it is. Clears redo. */
    void push (const MidiClip& before);
    bool undo (MidiClip& clip);
    bool redo (MidiClip& clip);
    bool canUndo() const noexcept { return ! undoStack.empty(); }
    bool canRedo() const noexcept { return ! redoStack.empty(); }
    /** The visit starts (again) from the clip as it is. */
    void clear();

    /** Names the state the clip is in now (never given to another state). */
    uint64_t present() const noexcept { return now.id; }
    /** The audio of the present state, once it has sounded. */
    const std::shared_ptr<const MidiAudio>& audio() const noexcept { return now.audio; }
    /** The state `id` plays, or played, `audio`. Past kMaxBytes the oldest steps between the start and now
        lose theirs (they are rendered again when they are reached). */
    void sounded (uint64_t id, std::shared_ptr<const MidiAudio> audio);
    bool hasAudio (uint64_t id) const noexcept;
    /** The step an undo / a redo goes to has its audio. */
    bool undoHasAudio() const noexcept { return canUndo() && undoStack.back().audio != nullptr; }
    bool redoHasAudio() const noexcept { return canRedo() && redoStack.back().audio != nullptr; }
    size_t audioBytes() const noexcept;

private:
    struct State
    {
        MidiClip clip;                             // (not of the present state: its owner has it)
        std::shared_ptr<const MidiAudio> audio;
        uint64_t id = 0;
    };
    std::vector<State> undoStack, redoStack;
    State now { {}, nullptr, 1 };
    uint64_t start = 1, nextId = 2;
    size_t maxBytes;
};

/** Builds a clip from messages in the order they were played (the engine's MIDI capture). */
class MidiRecorder
{
public:
    /** `at`: the message's time on the take's own axis. On a loop that is the linear time from the
        take's phase 0 until `folded` is set, then each new start is folded into the loop. A note-on
        before 0 (played before the take started) is ignored, and so is its note-off. A controller
        before 0 is the state the take starts in: the last value of each one away from rest is put
        at 0. `windowEnd` (>= 0): the message came after the take or overdub stopped recording at
        `windowEnd` (a pedal released late): it keeps its distance from that end instead of folding
        into the loop, so what the pedal held rings on past the loop end as it did. */
    void message (MidiClip&, int64_t at, const uint8_t* data, int size, int layer, int64_t windowEnd = -1);
    /** A loop's length became known: fold the starts recorded so far. */
    void fold (MidiClip&);
    /** Keys still down end at `at` (linear time). */
    void release (MidiClip&, int64_t at);
    bool holding() const noexcept;
    bool folded = false;

private:
    struct Open { uint32_t id; int64_t start; };
    std::array<std::vector<Open>, 16 * 128> open;
    std::vector<MidiControl> before;   // the controllers' state before 0, one entry each
    bool beforeDone = false;
    int64_t takeLateFrom = -1;          // a late message of the take recorded before the fold
    void flushBefore (MidiClip&);
};

namespace MidiRender
{
    /** The take's dry stereo sound: its instrument (preset and macros) playing its notes and controls,
        times its trim. A cyclic clip is `length` samples with what rings on past the end (up to
        `tailSeconds`) added over its start, as the loop sounds once it is playing; otherwise exactly
        `length` samples. False (with `error`) when the clip names no built-in instrument, and when `stop`
        was set. Any thread but the audio thread (it allocates). */
    bool render (const MidiClip&, double sampleRate, std::vector<float>& left, std::vector<float>& right,
                 juce::String& error, double tailSeconds = 4.0, const std::atomic<bool>* stop = nullptr);

    /** The sound a loop is recorded with: an instrument, the trim, the effects with the plugins between
        them, and the pan (the engine's order). MidiTakes::soundNow makes one of a cell; it renders once:
        plugin instances it holds are restarted before each render. */
    struct Sound
    {
        juce::String id, name;                    // the preset (empty: a plugin) and what the UI calls it
        std::shared_ptr<Instrument> plugin;       // null: the preset `id`, created for the render
        std::array<float, kInstrumentMacros> macros {};
        float trim = 1.0f;
        FxStackConfig fx;                         // empty: Live FX is off
        std::shared_ptr<FxInserts> inserts;
        float left = 1.0f, right = 1.0f;          // the pan's gains
        double bpm = 120.0;
        double rate = 48000.0;                    // the clip rate it was made for (its plugins run at it)
        juce::String pluginState, insertState;    // what `plugin` and `inserts` were made from

        /** `clip` names this as what it is played on, and holds nothing its notes do not say. */
        void describe (MidiClip& clip) const;
    };
    constexpr int kBlock = 512;
    /** The loop recorded again from its notes through `sound`: `clip.length` samples in stereo, where the
        live sound would lie (the latency of the instrument and the effects is taken out), with what rings on
        past the end added over the start: up to 4 s, with effects or a plugin up to 8 s, less after 2.5 s of
        silence. False with `error` when it cannot be played or a plugin failed, and when `stop` was set.
        Any thread but the audio thread; the caller destroys the sound on the message thread. */
    bool render (const MidiClip&, const Sound&, double sampleRate, std::vector<float>& left, std::vector<float>& right,
                 juce::String& error, const std::atomic<bool>* stop = nullptr);
}

namespace MidiJson
{
    /** {"instrument", "name", "macros", "trim", "early", "gaps", "cyclic", "length", "exactLength", "notes": [[start,
        length, pitch, velocity, channel]...], "controls": [[at, status, data1, data2]...]}. */
    juce::var toVar (const MidiClip&);
    /** Null when `v` is not such an object (an older project has no "midi": its takes are audio only). */
    std::shared_ptr<MidiClip> fromVar (const juce::var& v);
}
} // namespace lm
