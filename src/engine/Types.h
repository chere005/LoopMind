#pragma once

#include <algorithm>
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
