#pragma once

#include <cstdint>

namespace lm
{
/** Discrete footswitch / keyboard actions. Persisted by id string, not by value. */
enum class Action : uint8_t
{
    Cycle,              // Rec / Play / Mute (or Overdub) cycle on the selected slot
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
    ToggleBoardMode,
    ToggleBoardOverlay,
    ShowTuner,
    DismissTuner,
    ClearTrack1,
    ClearTrack2,
    ClearTrack3,
    ClearTrack4,
    RecallPreset1,
    RecallPreset2,
    RecallPreset3,
    RecallPreset4,
    PrevPresetBank,
    NextPresetBank,
    ToggleDrive,
    ToggleChorus,
    ToggleDelay,
    ToggleReverb,
    TapDelay,
    ToggleFxExpression,
    DuplicateTrack,     // new track with the selected track's FX stack and settings, empty clips
    // ---- one-mode board layout (append only: ids are persisted)
    UndoTrack1,         // undo the last layer of track N (one layer left: clear it)
    UndoTrack2,
    UndoTrack3,
    UndoTrack4,
    PlayStopAll,        // stop everything (as StopAll), or play the selected scene when stopped
    TogglePedalMode,    // toe switch: pedal between wah and volume
    AddTrack,           // append an empty track and make it live (records nothing)
    ToggleSwitchMode,   // board A-D: TRACKS <-> SCENES
    PageSwitchesUp,     // board A-D: the next four tracks / scenes
    PageSwitchesDown,   // board A-D: the previous four
    // ---- two-mode board (LOOPER / PEDALBOARD), append only
    StompSwitch,        // the effect this board switch is assigned in the current mode (BoardStomps.h)
    UndoLive,           // undo the live track's last layer in the selected scene (one layer left: clear it)
    NextPreset,         // the next FX preset (factory, then user) on the input chain
    PrevPreset,         // the previous one
    // ---- pedal targets (PEDALBOARD, Logic layout), append only: what the pedal's WAH position plays
    AimPedalWah,        // the wah (the default target); turns the Whammy off
    AimPedalWhammy,     // the Whammy on and the pedal sweeps it (the wah off); again: released
    AimPedalGain,       // Drive 1's drive amount; again: released
    AimPedalDelayTime,  // the delay time, 100-800 ms; again: released
    // ---- press to mute, append only
    TogglePressMode,    // a track press on a playing loop: MUTE <-> OVERDUB
    // ---- instrument slot, append only (learnable on a keyboard control or the board)
    NextInstrument,     // the next built-in instrument preset on the keys' track
    PrevInstrument,     // the previous one
    // ---- keyboard track step, append only
    NextTrackOrNew,     // next track; past a non-empty last track: one new empty track; from an empty last track: wraps to 1
    // ---- second foot controller (Behringer FCB1010, Fcb1010Profile.h) and TAP's scene switch, append only
    FcbTrack1,          // a press of FCB switch 1-4: what an FBV A-D press in TRACKS does, on track 1-4 (5-8 on FCB page 2)
    FcbTrack2,
    FcbTrack3,
    FcbTrack4,
    ToggleFcbTrackPage, // the FCB's own track page: 1-4 <-> 5-8
    FcbScene1,          // FCB switch 6-9: what an FBV A-D press in SCENES does, scene 1-4 (5-8 on FCB page 2)
    FcbScene2,
    FcbScene3,
    FcbScene4,
    ToggleFcbScenePage, // the FCB's own scene page: 1-4 <-> 5-8
    ToggleSceneSwitch,  // scene switch: at the end of the loop <-> immediately (FBV HOLD FUNCTION 2 / BANK UP in LOOPER)
    PagePreset1,        // current preset page, independent of the legacy FX / preset banks
    PagePreset2,
    PagePreset3,
    PagePreset4,
    ToggleSongLoop,
    Count
};

constexpr int kNumActions = (int) Action::Count;
constexpr bool isPagePreset (Action a) noexcept { return a >= Action::PagePreset1 && a <= Action::PagePreset4; }
constexpr int pagePresetIndex (Action a) noexcept { return (int) a - (int) Action::PagePreset1; }

/** What the pedal in its WAH position plays (FbvPerformance::pedalAim). Wah is the default;
    the others are "aimed" by a switch (Action::AimPedal*, BoardStomps pedal codes) and
    released by pressing that switch again. The VOL position stays the input volume. */
enum class PedalAim : uint8_t { Wah, Whammy, Gain, DelayTime, Count };

constexpr int kNumPedalAims = (int) PedalAim::Count;

constexpr Action aimAction (PedalAim aim) noexcept { return (Action) ((int) Action::AimPedalWah + (int) aim); }
constexpr bool isAimAction (Action a) noexcept { return a >= Action::AimPedalWah && a <= Action::AimPedalDelayTime; }
constexpr PedalAim aimOf (Action a) noexcept { return (PedalAim) ((int) a - (int) Action::AimPedalWah); }

/** The board sticker of a pedal target: "WAH", "WHAMMY", "GAIN", "DLY TIME". */
inline const char* pedalAimLabel (PedalAim aim) noexcept
{
    switch (aim)
    {
        case PedalAim::Wah:       return "WAH";
        case PedalAim::Whammy:    return "WHAMMY";
        case PedalAim::Gain:      return "GAIN";
        case PedalAim::DelayTime: return "DLY TIME";
        case PedalAim::Count:     break;
    }
    return "";
}

/** The pedal's DLY TIME range (ms): heel 100, toe 800. */
constexpr float kPedalDelayMinMs = 100.0f;
constexpr float kPedalDelayMaxMs = 800.0f;
constexpr int kNumDirectCycleTracks = 8;

/** Continuous (expression pedal / knob) targets, driven by CC value 0..127. */
enum class Continuous : uint8_t
{
    SelectedTrackVolume,
    MasterVolume,
    OverdubFeedback,
    MetronomeLevel,
    Expression,         // switchable: selected track volume or overdub feedback (toe switch)
    FxExpression,
    LivePedal,          // the input chain: wah if it has one (toe in wah position), else volume
    // ---- the FCB1010's pedals, append only: the fader's own position law (heel silent, halfway 0 dB, toe +12 dB)
    LiveTrackFader,     // the live track's volume fader
    MasterFader,        // the master output fader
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
        case Action::Cycle:           return "Rec / Play / Mute (selected)";
        case Action::StopTrack:       return "Stop selected track";
        case Action::StopAll:         return "Stop all";
        case Action::Undo:            return "Undo layer";
        case Action::Redo:            return "Redo layer";
        case Action::PrevTrack:       return "Select previous track";
        case Action::NextTrack:       return "Select next track";
        case Action::PrevScene:       return "Select previous scene";
        case Action::NextScene:       return "Select next scene";
        case Action::LaunchScene:     return "Launch selected scene";
        case Action::ToggleMetronome: return "Start / mute click";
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
        case Action::ToggleBoardMode: return "Switch LOOPER / PEDALBOARD";
        case Action::ToggleBoardOverlay: return "Show / hide board";
        case Action::ShowTuner: return "Open tuner";
        case Action::DismissTuner: return "Close tuner";
        case Action::ClearTrack1: return "Clear track 1 slot";
        case Action::ClearTrack2: return "Clear track 2 slot";
        case Action::ClearTrack3: return "Clear track 3 slot";
        case Action::ClearTrack4: return "Clear track 4 slot";
        case Action::RecallPreset1: return "FX preset 1 of bank (Input FX)";
        case Action::RecallPreset2: return "FX preset 2 of bank (Input FX)";
        case Action::RecallPreset3: return "FX preset 3 of bank (Input FX)";
        case Action::RecallPreset4: return "FX preset 4 of bank (Input FX)";
        case Action::PrevPresetBank: return "Previous preset bank";
        case Action::NextPresetBank: return "Next preset bank";
        case Action::ToggleDrive: return "Drive on/off";
        case Action::ToggleChorus: return "Chorus on/off";
        case Action::ToggleDelay: return "Delay on/off";
        case Action::ToggleReverb: return "Reverb on/off";
        case Action::TapDelay: return "Tap delay time";
        case Action::ToggleFxExpression: return "Expression: Wah / Volume";
        case Action::DuplicateTrack: return "Duplicate selected track (same FX)";
        case Action::UndoTrack1: return "Undo layer on track 1 (clear if one)";
        case Action::UndoTrack2: return "Undo layer on track 2 (clear if one)";
        case Action::UndoTrack3: return "Undo layer on track 3 (clear if one)";
        case Action::UndoTrack4: return "Undo layer on track 4 (clear if one)";
        case Action::PlayStopAll: return "Stop all / play all";
        case Action::TogglePedalMode: return "Pedal: wah / volume";
        case Action::AddTrack: return "Add track (live, not recording)";
        case Action::ToggleSwitchMode: return "A-D: tracks / scenes";
        case Action::PageSwitchesUp: return "A-D: next four";
        case Action::PageSwitchesDown: return "A-D: previous four";
        case Action::StompSwitch: return "Assigned scene, effect or preset";
        case Action::UndoLive: return "Undo layer on the selected track (clear if one)";
        case Action::NextPreset: return "Next FX preset (Input FX)";
        case Action::PrevPreset: return "Previous FX preset (Input FX)";
        case Action::AimPedalWah: return "Pedal: wah (Whammy off)";
        case Action::AimPedalWhammy: return "Pedal: Whammy on / off";
        case Action::AimPedalGain: return "Pedal: Drive 1 gain";
        case Action::AimPedalDelayTime: return "Pedal: delay time";
        case Action::TogglePressMode: return "Track press: mute / overdub";
        case Action::NextInstrument: return "Next instrument preset (keys' track)";
        case Action::PrevInstrument: return "Previous instrument preset (keys' track)";
        case Action::NextTrackOrNew: return "Next track (a new empty one after the last)";
        case Action::FcbTrack1: return "FCB: track 1 (5 on page 2) record / play / mute";
        case Action::FcbTrack2: return "FCB: track 2 (6 on page 2) record / play / mute";
        case Action::FcbTrack3: return "FCB: track 3 (7 on page 2) record / play / mute";
        case Action::FcbTrack4: return "FCB: track 4 (8 on page 2) record / play / mute";
        case Action::ToggleFcbTrackPage: return "FCB: tracks 1-4 / 5-8";
        case Action::FcbScene1: return "FCB: launch scene 1 (5 on page 2)";
        case Action::FcbScene2: return "FCB: launch scene 2 (6 on page 2)";
        case Action::FcbScene3: return "FCB: launch scene 3 (7 on page 2)";
        case Action::FcbScene4: return "FCB: launch scene 4 (8 on page 2)";
        case Action::ToggleFcbScenePage: return "FCB: scenes 1-4 / 5-8";
        case Action::ToggleSceneSwitch: return "Scene switch: at loop end / immediately";
        case Action::PagePreset1: return "Preset 1 of page (Input FX)";
        case Action::PagePreset2: return "Preset 2 of page (Input FX)";
        case Action::PagePreset3: return "Preset 3 of page (Input FX)";
        case Action::PagePreset4: return "Preset 4 of page (Input FX)";
        case Action::ToggleSongLoop: return "Toggle Multitrack loop";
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
        case Action::ToggleBoardMode: return "toggleBoardMode";
        case Action::ToggleBoardOverlay: return "toggleBoardOverlay";
        case Action::ShowTuner: return "showTuner";
        case Action::DismissTuner: return "dismissTuner";
        case Action::ClearTrack1: return "clearTrack1";
        case Action::ClearTrack2: return "clearTrack2";
        case Action::ClearTrack3: return "clearTrack3";
        case Action::ClearTrack4: return "clearTrack4";
        case Action::RecallPreset1: return "recallPreset1";
        case Action::RecallPreset2: return "recallPreset2";
        case Action::RecallPreset3: return "recallPreset3";
        case Action::RecallPreset4: return "recallPreset4";
        case Action::PrevPresetBank: return "prevPresetBank";
        case Action::NextPresetBank: return "nextPresetBank";
        case Action::ToggleDrive: return "toggleDrive";
        case Action::ToggleChorus: return "toggleChorus";
        case Action::ToggleDelay: return "toggleDelay";
        case Action::ToggleReverb: return "toggleReverb";
        case Action::TapDelay: return "tapDelay";
        case Action::ToggleFxExpression: return "toggleFxExpression";
        case Action::DuplicateTrack: return "duplicateTrack";
        case Action::UndoTrack1: return "undoTrack1";
        case Action::UndoTrack2: return "undoTrack2";
        case Action::UndoTrack3: return "undoTrack3";
        case Action::UndoTrack4: return "undoTrack4";
        case Action::PlayStopAll: return "playStopAll";
        case Action::TogglePedalMode: return "togglePedalMode";
        case Action::AddTrack: return "addTrack";
        case Action::ToggleSwitchMode: return "toggleSwitchMode";
        case Action::PageSwitchesUp: return "pageSwitchesUp";
        case Action::PageSwitchesDown: return "pageSwitchesDown";
        case Action::StompSwitch: return "stompSwitch";
        case Action::UndoLive: return "undoLive";
        case Action::NextPreset: return "nextPreset";
        case Action::PrevPreset: return "prevPreset";
        case Action::AimPedalWah: return "aimPedalWah";
        case Action::AimPedalWhammy: return "aimPedalWhammy";
        case Action::AimPedalGain: return "aimPedalGain";
        case Action::AimPedalDelayTime: return "aimPedalDelayTime";
        case Action::TogglePressMode: return "togglePressMode";
        case Action::NextInstrument: return "nextInstrument";
        case Action::PrevInstrument: return "prevInstrument";
        case Action::NextTrackOrNew: return "nextTrackOrNew";
        case Action::FcbTrack1: return "fcbTrack1";
        case Action::FcbTrack2: return "fcbTrack2";
        case Action::FcbTrack3: return "fcbTrack3";
        case Action::FcbTrack4: return "fcbTrack4";
        case Action::ToggleFcbTrackPage: return "toggleFcbTrackPage";
        case Action::FcbScene1: return "fcbScene1";
        case Action::FcbScene2: return "fcbScene2";
        case Action::FcbScene3: return "fcbScene3";
        case Action::FcbScene4: return "fcbScene4";
        case Action::ToggleFcbScenePage: return "toggleFcbScenePage";
        case Action::ToggleSceneSwitch: return "toggleSceneSwitch";
        case Action::PagePreset1: return "pagePreset1";
        case Action::PagePreset2: return "pagePreset2";
        case Action::PagePreset3: return "pagePreset3";
        case Action::PagePreset4: return "pagePreset4";
        case Action::ToggleSongLoop: return "toggleSongLoop";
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
        case Continuous::FxExpression:        return "Expression (Wah / Volume)";
        case Continuous::LivePedal:           return "Pedal: input volume (VOL) / wah (WAH)";
        case Continuous::LiveTrackFader:      return "Live track volume (fader: heel off, middle 0 dB, toe +12 dB)";
        case Continuous::MasterFader:         return "Master volume (fader: heel off, middle 0 dB, toe +12 dB)";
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
        case Continuous::FxExpression:        return "fxExpression";
        case Continuous::LivePedal:           return "livePedal";
        case Continuous::LiveTrackFader:      return "liveTrackFader";
        case Continuous::MasterFader:         return "masterFader";
        case Continuous::Count:               break;
    }
    return "";
}

constexpr bool isFcbTrackAction (Action a) noexcept { return a >= Action::FcbTrack1 && a <= Action::FcbTrack4; }
constexpr bool isFcbSceneAction (Action a) noexcept { return a >= Action::FcbScene1 && a <= Action::FcbScene4; }

inline const char* targetName (Target t)
{
    return t.isContinuous() ? continuousName (t.getContinuous()) : actionName (t.getAction());
}

inline const char* targetId (Target t)
{
    return t.isContinuous() ? continuousId (t.getContinuous()) : actionId (t.getAction());
}
} // namespace lm
