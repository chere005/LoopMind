#pragma once

#include <cstdint>

namespace lm
{
/** Discrete footswitch / keyboard actions. Persisted by id string, not by value. */
enum class Action : uint8_t
{
    Cycle,              // Rec/Play/Overdub cycle on the selected slot
    StopTrack,          // stop the selected track
    StopAll,
    Undo,
    Redo,
    PrevTrack,
    NextTrack,
    PrevScene,
    NextScene,
    LaunchScene,        // launch the selected scene
    ToggleMetronome,
    TapTempo,
    ClearSlot,          // clear the selected slot
    CycleTrack1,        // direct track cycle: cycle on track N in the selected scene
    CycleTrack2,
    CycleTrack3,
    CycleTrack4,
    CycleTrack5,
    CycleTrack6,
    CycleTrack7,
    CycleTrack8,
    ToggleExpressionTarget, // flip the expression pedal between track volume and overdub feedback
    Count
};

constexpr int kNumActions = (int) Action::Count;
constexpr int kNumDirectCycleTracks = 8;

/** Continuous (expression pedal / knob) targets, driven by CC value 0..127. */
enum class Continuous : uint8_t
{
    SelectedTrackVolume,
    MasterVolume,
    OverdubFeedback,
    MetronomeLevel,
    Expression,         // switchable: selected track volume or overdub feedback (toe switch)
    Count
};

constexpr int kNumContinuous = (int) Continuous::Count;

/** A mapping target: either a discrete Action or a Continuous parameter. */
struct Target
{
    static constexpr uint8_t kContinuousBase = 128;

    uint8_t code = 0;

    static Target action (Action a) noexcept           { return { (uint8_t) a }; }
    static Target continuous (Continuous c) noexcept   { return { (uint8_t) (kContinuousBase + (uint8_t) c) }; }

    bool isContinuous() const noexcept     { return code >= kContinuousBase; }
    Action getAction() const noexcept      { return (Action) code; }
    Continuous getContinuous() const noexcept { return (Continuous) (code - kContinuousBase); }
    bool isValid() const noexcept
    {
        return isContinuous() ? (code - kContinuousBase) < kNumContinuous : code < kNumActions;
    }
    bool operator== (const Target& o) const noexcept { return code == o.code; }
};

enum class ExpressionTarget : uint8_t
{
    TrackVolume,
    Feedback
};

inline const char* actionName (Action a)
{
    switch (a)
    {
        case Action::Cycle:           return "Rec / Play / Overdub (selected)";
        case Action::StopTrack:       return "Stop selected track";
        case Action::StopAll:         return "Stop all";
        case Action::Undo:            return "Undo layer";
        case Action::Redo:            return "Redo layer";
        case Action::PrevTrack:       return "Select previous track";
        case Action::NextTrack:       return "Select next track";
        case Action::PrevScene:       return "Select previous scene";
        case Action::NextScene:       return "Select next scene";
        case Action::LaunchScene:     return "Launch selected scene";
        case Action::ToggleMetronome: return "Metronome on/off";
        case Action::TapTempo:        return "Tap tempo";
        case Action::ClearSlot:       return "Clear selected slot";
        case Action::CycleTrack1:     return "Cycle track 1";
        case Action::CycleTrack2:     return "Cycle track 2";
        case Action::CycleTrack3:     return "Cycle track 3";
        case Action::CycleTrack4:     return "Cycle track 4";
        case Action::CycleTrack5:     return "Cycle track 5";
        case Action::CycleTrack6:     return "Cycle track 6";
        case Action::CycleTrack7:     return "Cycle track 7";
        case Action::CycleTrack8:     return "Cycle track 8";
        case Action::ToggleExpressionTarget: return "Expression: volume / feedback";
        case Action::Count:           break;
    }
    return "?";
}

inline const char* actionId (Action a)
{
    switch (a)
    {
        case Action::Cycle:           return "cycle";
        case Action::StopTrack:       return "stopTrack";
        case Action::StopAll:         return "stopAll";
        case Action::Undo:            return "undo";
        case Action::Redo:            return "redo";
        case Action::PrevTrack:       return "prevTrack";
        case Action::NextTrack:       return "nextTrack";
        case Action::PrevScene:       return "prevScene";
        case Action::NextScene:       return "nextScene";
        case Action::LaunchScene:     return "launchScene";
        case Action::ToggleMetronome: return "toggleMetronome";
        case Action::TapTempo:        return "tapTempo";
        case Action::ClearSlot:       return "clearSlot";
        case Action::CycleTrack1:     return "cycleTrack1";
        case Action::CycleTrack2:     return "cycleTrack2";
        case Action::CycleTrack3:     return "cycleTrack3";
        case Action::CycleTrack4:     return "cycleTrack4";
        case Action::CycleTrack5:     return "cycleTrack5";
        case Action::CycleTrack6:     return "cycleTrack6";
        case Action::CycleTrack7:     return "cycleTrack7";
        case Action::CycleTrack8:     return "cycleTrack8";
        case Action::ToggleExpressionTarget: return "toggleExpressionTarget";
        case Action::Count:           break;
    }
    return "";
}

inline const char* continuousName (Continuous c)
{
    switch (c)
    {
        case Continuous::SelectedTrackVolume: return "Selected track volume";
        case Continuous::MasterVolume:        return "Master volume";
        case Continuous::OverdubFeedback:     return "Overdub feedback";
        case Continuous::MetronomeLevel:      return "Metronome level";
        case Continuous::Expression:          return "Expression (volume / feedback)";
        case Continuous::Count:               break;
    }
    return "?";
}

inline const char* continuousId (Continuous c)
{
    switch (c)
    {
        case Continuous::SelectedTrackVolume: return "selectedTrackVolume";
        case Continuous::MasterVolume:        return "masterVolume";
        case Continuous::OverdubFeedback:     return "overdubFeedback";
        case Continuous::MetronomeLevel:      return "metronomeLevel";
        case Continuous::Expression:          return "expression";
        case Continuous::Count:               break;
    }
    return "";
}

inline const char* targetName (Target t)
{
    return t.isContinuous() ? continuousName (t.getContinuous()) : actionName (t.getAction());
}

inline const char* targetId (Target t)
{
    return t.isContinuous() ? continuousId (t.getContinuous()) : actionId (t.getAction());
}
} // namespace lm
