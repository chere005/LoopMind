#pragma once

#include <cstdint>

namespace lm
{
constexpr int kMaxTracks = 16;
constexpr int kMaxScenes = 16;
constexpr int kMaxDeviceChannels = 64;
constexpr int kDefaultTrackCount = 1;
constexpr int kDefaultSceneCount = 8;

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
