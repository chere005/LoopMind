#pragma once

#include "Song.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace lm
{
/** Song recording (docs/SONG-TRACKS.md, point 4): takes of any length are written into
    preallocated chunks of 10 s of stereo audio at the device rate. The message thread keeps
    a queue of free chunks topped up and the audio thread fills them; a filled chunk travels
    back with its peaks, the message thread appends it to the growing take and reuses it. */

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
};

/** Progress of the take being recorded, any thread. */
struct SongRecordStatus
{
    bool active = false;       // a take is running (started on the audio thread, not yet ended)
    bool requested = false;    // startSongRecord was called and the take has not been delivered yet
    int songTrack = -1;
    int64_t start = 0;         // punch-in song position
    int64_t length = 0;        // samples recorded so far (updated about every 50 ms)
};

constexpr double kSongChunkSeconds = 10.0;

/** One preallocated chunk. Owned by the message thread; lent to the audio thread through the
    free / filled queues. */
struct SongRecChunk
{
    static constexpr int kBins = 200;            // peaks per chunk: one per 50 ms
    std::array<std::vector<float>, 2> channel;   // chunkSamples each
    int used = 0;                                // samples written
    int binSamples = 0;                          // samples per peak bin
    std::array<float, kBins> peaks {};           // max |sample| (both channels) per bin of binSamples
};

/** Audio thread -> message thread, in order: a take starts, a chunk of it, the take ends. */
struct SongRecMsg
{
    enum class Type : uint8_t { Started, Chunk, Ended };
    Type type = Type::Started;
    SongRecChunk* chunk = nullptr;                // Chunk
    int songTrack = 0;                            // Started
    int64_t start = 0;                            // Started: punch-in song position
    bool stereo = false;                          // Started
    SongRecordEnd end = SongRecordEnd::Punched;   // Ended
    int64_t length = 0;                           // Ended: samples in the take
    int64_t endSample = 0;                        // Ended: song sample the take ended at (start + length)
    bool loopsDropped = false;                    // Ended: the loop event queue overflowed
};
} // namespace lm
