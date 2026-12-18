#pragma once

#include "Song.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace lm
{
static_assert (kMaxSongTracks < 32);
constexpr uint32_t songTrackBit (int st) noexcept
{
    return st >= 0 && st < kMaxSongTracks ? (1u << st) : 0u;
}

/** Song recording (docs/SONG-TRACKS.md, point 4): takes of any length are written into
    preallocated chunks of 10 s of stereo audio at the device rate. The message thread keeps
    a queue of free chunks topped up. Each chunk is shared by all tracks in a punch, so they
    always have the same start, length and end reason, even if the free queue runs dry. */

/** How a take ended. */
enum class SongRecordEnd : uint8_t
{
    Punched,          // punched out (stopSongRecord)
    TransportStopped, // the song transport was stopped
    Located,          // the song playhead jumped (a locate): the take is cut at the jump
    Starved,          // the free chunks ran out (the message thread did not keep up): the take stops cleanly
    Cancelled         // nothing recorded: refused, cancelled while arming, or the device restarted
};

inline const char* toString (SongRecordEnd e)
{
    switch (e)
    {
        case SongRecordEnd::Punched:          return "Punched";
        case SongRecordEnd::TransportStopped: return "TransportStopped";
        case SongRecordEnd::Located:          return "Located";
        case SongRecordEnd::Starved:          return "Starved";
        case SongRecordEnd::Cancelled:        return "Cancelled";
    }
    return "?";
}

/** A LOOPER loop (track, scene) audible from `start` to `end` (song samples; -1 while still playing).
    `readPos` is the loop's read position (a clip sample index) at `start`. */
struct SongLoopSpan
{
    int track = 0, scene = 0;
    int64_t start = 0, end = -1, readPos = 0;
};

/** Audio thread -> message thread, while a take runs: a loop became audible / stopped being audible
    at song sample `at`. */
struct SongLoopEvent
{
    int64_t at = 0;
    int64_t readPos = 0;       // start edges: the loop read position at `at`
    int16_t track = 0, scene = 0;
    bool start = true;
};

/** One pass of a loop-region take: `length` samples starting `offset` samples into the take's
    continuous timeline, played at song position `at`. */
struct SongPassSpan
{
    int64_t offset = 0, length = 0, at = 0;
};

/** Split a take of `length` timeline samples, punched in at song position `start`, into its
    passes over the loop region [first, last). The first pass runs from the punch-in to the loop
    end, every later one from `first` for at most last - first samples. A take that never
    reaches the loop end (no region, or punched in at or past its end) is one pass. Because the
    timeline is already latency-compensated, input that arrived late (after the wrap) is part
    of the pass it was played in. Message thread / UI (allocates). */
inline std::vector<SongPassSpan> songLoopPasses (int64_t start, int64_t first, int64_t last, int64_t length)
{
    std::vector<SongPassSpan> passes;
    if (length <= 0)
        return passes;
    const auto period = last - first;
    if (period <= 0 || start >= last || length <= last - start)
    {
        passes.push_back ({ 0, length, start });
        return passes;
    }
    passes.push_back ({ 0, last - start, start });
    for (auto offset = last - start; offset < length; offset += period)
        passes.push_back ({ offset, std::min (period, length - offset), first });
    return passes;
}

/** The pass a loop-region take is in after `length` samples (the last of songLoopPasses),
    without allocating. */
inline SongPassSpan songCurrentPass (int64_t start, int64_t first, int64_t last, int64_t length)
{
    const auto period = last - first;
    length = std::max<int64_t> (0, length);
    if (period <= 0 || start >= last || length <= last - start)
        return { 0, length, start };
    const auto later = length - (last - start);   // > 0
    const auto done = (later - 1) / period;       // whole later passes before the current one
    const auto offset = last - start + done * period;
    return { offset, length - offset, first };
}

/** A finished take: it belongs on `songTrack` at song position `start` (the punch-in sample).
    `take` is null when nothing was recorded (`end` says why). The take holds dry input with
    the song track's input trim applied, aligned for input / output latency (recording and
    playback are sample-aligned like a LOOPER recording). */
struct SongRecording
{
    int songTrack = 0;
    int64_t start = 0;
    std::shared_ptr<SongTake> take;
    SongRecordEnd end = SongRecordEnd::Punched;
    /** Every LOOPER loop that played during the take (docs/SONG-TRACKS.md, "Loops captured while
        SONG records"), clamped to [start, endSample). Empty for a take that never started. */
    std::vector<SongLoopSpan> loops;
    int64_t endSample = 0;        // song sample where the take ended (start + its length)
    bool loopsDropped = false;    // the event queue overflowed: some loop edges are missing
    /** One result per recorded strip in ascending order. Only the first carries loop captures. */
    bool moreTracks = false;

    /** Loop-region recording: every pass over the region, oldest first, each its own take at
        its own song position (`take` and `start` above are then the newest whole pass, the one
        meant to sound: passes[newestPass]). Empty for an ordinary take (one pass). */
    struct Pass
    {
        int64_t start = 0;
        std::shared_ptr<SongTake> take;
        int64_t offset = 0;   // where the pass begins on the take's continuous timeline (its MIDI times)
    };
    std::vector<Pass> passes;
    int newestPass = -1;
    /** The take's MIDI capture events carry this (Engine::MidiCaptureEvent::serial). */
    uint32_t serial = 0;
};

/** Progress of the take being recorded, any thread. */
struct SongRecordStatus
{
    bool active = false;       // a take is running (started on the audio thread, not yet ended)
    bool requested = false;    // startSongRecord was called and the take has not been delivered yet
    int songTrack = -1;
    int64_t start = 0;         // punch-in song position
    int64_t length = 0;        // samples recorded so far (updated about every 50 ms)
    /** The loop region the take records passes over (songLoopPasses); equal when it does not loop. */
    int64_t loopFirst = 0, loopLast = 0;
};

constexpr double kSongChunkSeconds = 10.0;

/** One preallocated chunk. Owned by the message thread; lent to the audio thread through the
    free / filled queues. */
struct SongRecChunk
{
    static constexpr int kBins = 200;            // peaks per chunk: one per 50 ms
    // Consecutive regions in ascending song-track order. Whole bins keep the peak grid
    // aligned across boundaries without allocating a separate pool for every track.
    std::array<std::vector<float>, 2> channel;
    int used = 0;                                // samples written per track
    int binSamples = 0;                          // samples per peak bin
    int stride = 0;                              // samples reserved per track
};

/** Audio thread -> message thread, in order: a take starts, a chunk of it, the take ends. */
struct SongRecMsg
{
    enum class Type : uint8_t { Started, Chunk, Ended };
    Type type = Type::Started;
    SongRecChunk* chunk = nullptr;                // Chunk
    int64_t start = 0;                            // Started: punch-in song position
    uint32_t stereoMask = 0;                      // Started: strips that record two channels
    std::array<int64_t, kMaxSongTracks> latency {}; // Started: samples to skip at each input
    int64_t loopFirst = 0, loopLast = 0;          // Started: the loop region it records passes over (equal: none)
    SongRecordEnd end = SongRecordEnd::Punched;   // Ended
    int64_t length = 0;                           // Ended: samples in the take
    int64_t endSample = 0;                        // Ended: song sample the take ended at (start + length)
    bool loopsDropped = false;                    // Ended: the loop event queue overflowed
    uint32_t serial = 0;                          // Started: names the take's MIDI (Engine::MidiCaptureEvent)
};
} // namespace lm
