#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace lm
{
constexpr int kMaxTracks = 16;
constexpr int kMaxScenes = 16;
/** SONG tracks: their own strips, independent of the LOOPER tracks (docs/SONG-TRACKS.md). */
constexpr int kMaxSongTracks = 16;
constexpr int kMaxDeviceChannels = 64;
constexpr int kDefaultTrackCount = 1;
constexpr int kDefaultSceneCount = 8;

/** The first slot "+ Instrument" fills: track 5, the first switch of the board's second page. */
constexpr int kFirstInstrumentSlot = 4;

/** Which of the kMaxTracks track slots hold a track. A slot is what the board's switches and the
    keyboard's track buttons address (slot 4 = track 5), so tracks 1 and 5 can exist without 2-4:
    slots below `count` with their bit in `unused` hold none, and `count - 1` always holds one. An
    unused slot has no loops, no MON, no solo and no instrument, so it is silent. */
struct TrackSlots
{
    int count = 1;
    uint16_t unused = 0;

    bool operator== (const TrackSlots&) const = default;
    bool used (int t) const noexcept { return t >= 0 && t < count && ((unused >> t) & 1u) == 0; }
    int number() const noexcept
    {
        int n = 0;
        for (int t = 0; t < count; ++t)
            n += used (t) ? 1 : 0;
        return n;
    }
    bool full() const noexcept { return number() >= kMaxTracks; }
    /** The next used slot after / before t, or -1. */
    int next (int t) const noexcept
    {
        for (++t; t < count; ++t)
            if (used (t)) return t;
        return -1;
    }
    int previous (int t) const noexcept
    {
        for (--t; t >= 0; --t)
            if (used (t)) return t;
        return -1;
    }
    /** t when it is used, else the used slot before it, else the one after it. */
    int nearest (int t) const noexcept
    {
        if (used (t)) return t;
        const auto before = previous (std::min (t, count));
        return before >= 0 ? before : std::max (0, next (t));
    }
    /** The lowest unused slot from `from` up, else the lowest one at all; -1 when all are used. */
    int free (int from = 0) const noexcept
    {
        for (int t = std::max (0, from); t < kMaxTracks; ++t)
            if (! used (t)) return t;
        for (int t = 0; t < kMaxTracks; ++t)
            if (! used (t)) return t;
        return -1;
    }
    TrackSlots with (int t) const noexcept
    {
        auto s = *this;
        for (int u = count; u < t; ++u)
            s.unused = (uint16_t) (s.unused | (1u << u));
        s.count = std::max (count, t + 1);
        s.unused = (uint16_t) (s.unused & ~(1u << t));
        return s;
    }
    TrackSlots without (int t) const noexcept
    {
        auto s = *this;
        s.unused = (uint16_t) (s.unused | (1u << t));
        return s.trimmed();
    }
    /** Where the track in each slot goes when the one in `from` moves to `to`: those between the two
        shift by one place over the used slots. */
    std::array<int, kMaxTracks> moved (int from, int to) const noexcept
    {
        std::array<int, kMaxTracks> places {};
        for (int t = 0; t < kMaxTracks; ++t)
            places[(size_t) t] = t;
        if (from == to || ! used (from) || ! used (to))
            return places;
        for (int t = from; t != to;)
        {
            const auto beside = to > from ? next (t) : previous (t);
            places[(size_t) beside] = t;
            t = beside;
        }
        places[(size_t) from] = to;
        return places;
    }
    /** At least one track, and one in the last slot. */
    TrackSlots trimmed() const noexcept
    {
        auto s = *this;
        s.count = std::clamp (s.count, 1, kMaxTracks);
        while (s.count > 1 && ! s.used (s.count - 1))
            --s.count;
        s.unused = (uint16_t) (s.unused & ((1u << (s.count - 1)) - 1u));
        return s;
    }
};

/** A track's record input: first device channel, mono or the stereo pair (channel, channel + 1). */
struct TrackInput
{
    int channel = 0;
    bool stereo = false;
    bool operator== (const TrackInput&) const = default;
    bool valid() const noexcept { return channel >= 0 && channel + (stereo ? 1 : 0) < kMaxDeviceChannels; }
};
/** Clip slot state machine (see docs/DESIGN.md). "Queued" variants are expressed by a
    non-None Pending value next to the state (ArmedRecord is the queued-record state). */
enum class ClipState : uint8_t
{
    Empty,
    ArmedRecord,
    Recording,
    Playing,
    Overdubbing,
    Stopped
};

enum class Pending : uint8_t
{
    None,
    Record,
    Play,
    Stop,
    EndRecord
};

enum class Quantize : uint8_t
{
    Off,
    Beat,
    Bar,
    Loop
};

enum class LoopMode : uint8_t
{
    Free,
    Tempo
};

/** What a track press (A-D, Space, the record button, number keys, a grid click) does to a
    playing loop: Mute = mute / unmute the track (the loop keeps running in phase), Overdub =
    the 1.1.0 cycle (overdub, press again to play). */
enum class PressMode : uint8_t
{
    Mute,
    Overdub
};

/** When launching another scene takes over (Free mode): at the end of the playing scene's
    loop (the default), or at once on the press. */
enum class SceneSwitch : uint8_t
{
    LoopEnd,
    Immediate
};

/** The scene switch setting as the status bar and the board strip name it. */
inline const char* sceneSwitchName (SceneSwitch value) { return value == SceneSwitch::Immediate ? "immediately" : "at loop end"; }

/** When a press's mute / unmute lands: at once, or on the next beat / bar of the grid. */
enum class MuteTiming : uint8_t
{
    Instant,
    NextBeat,
    NextBar
};

/** The hold-to-undo of a press that started a recording, in seconds after the press (a setting:
    Engine::setRecordHoldSeconds, AppSettings::recordHoldSeconds). */
constexpr double kDefaultRecordHoldSeconds = 1.5, kMinRecordHoldSeconds = 0.6, kMaxRecordHoldSeconds = 3.0;
inline double clampRecordHoldSeconds (double seconds) noexcept
{
    return std::isnan (seconds) ? kDefaultRecordHoldSeconds : std::clamp (seconds, kMinRecordHoldSeconds, kMaxRecordHoldSeconds);
}

inline const char* toString (ClipState s)
{
    switch (s)
    {
        case ClipState::Empty:       return "Empty";
        case ClipState::ArmedRecord: return "ArmedRecord";
        case ClipState::Recording:   return "Recording";
        case ClipState::Playing:     return "Playing";
        case ClipState::Overdubbing: return "Overdubbing";
        case ClipState::Stopped:     return "Stopped";
    }
    return "?";
}
} // namespace lm
