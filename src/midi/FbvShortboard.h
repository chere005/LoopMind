#pragma once

#include "MidiAction.h"

namespace lm
{
/** Line 6 FBV Shortboard MkII controls.

    LoopMind ships one built-in board profile: with the "LoopMind" preset loaded into the
    board with Line 6 FBV Control, every switch sends a fixed momentary CC on channel 1 (see
    FbvLoopMindProfile.h), so the board works the moment it is plugged in, without a setup
    wizard. Any slot can still be re-learned in the MIDI panel; a learned binding replaces
    the built-in one for that slot. LoopMind never drives the board's LEDs or display. */
enum class BoardSlot : int8_t
{
    None = -1,
    BankUp = 0,
    BankDown,
    Function1,
    Function2,
    Stomp,
    Modulation,
    Delay,
    Reverb,
    A,
    B,
    C,
    D,
    Tap,
    ExpressionPedal,    // the pedal in its wah position
    ToeSwitch,
    ExpressionPedal2,   // the same pedal after the toe switch flipped it to its volume position
    ExpressionJack,     // PEDAL 2: an external expression pedal in the board's jack (append only)
    Count
};

constexpr int kNumBoardSlots = (int) BoardSlot::Count;

/** The board's two modes, switched by a tap on FUNCTION 2 (or the screen's LOOPER |
    PEDALBOARD switch, Tab):
      - Loop (LOOPER): A-D record / play / mute tracks (hold: undo), BANK pages A-D on the
        release (hold BANK UP: the scene switch, hold BANK DOWN: redo the selected track's layer),
        TAP stops / plays all (on the release; hold: tuner), FUNCTION 2 switches to
        PEDALBOARD (hold: the scene switch, at loop end / immediately),
        STOMP / MODULATION / DELAY / REVERB launch scenes 1-4 (on the release; hold: preset
        1-4 of the page).
      - Pedalboard (PEDALBOARD): the player's Logic Pro pedalboard. Every footswitch but
        FUNCTION 2 is a stompbox on the live track or aims the pedal (BoardStomps.h): BANK UP
        GAIN, FUNCTION 1 WHAMMY, BANK DOWN DLY TIME, STOMP Tremolo, MODULATION Chorus, DELAY,
        REVERB, A Auto-Funk, B Phaser, C Comp, D Drive 2, TAP Drive 1. Hold STOMP /
        MODULATION / DELAY / REVERB to recall presets 1-4 of the page on the live track (in
        LOOPER too). FUNCTION 2 still switches
        back to LOOPER on a tap; held, it records / overdubs / closes the live track's loop.
    A mapping entry keeps one target and hold per mode (MappingEntry::target / fxTarget). */
enum class BoardMode : uint8_t { Loop, Pedalboard };

inline BoardMode otherBoardMode (BoardMode mode) noexcept
{
    return mode == BoardMode::Loop ? BoardMode::Pedalboard : BoardMode::Loop;
}

inline const char* boardModeName (BoardMode mode) noexcept { return mode == BoardMode::Loop ? "LOOPER" : "PEDALBOARD"; }

struct BoardSlotInfo
{
    const char* id;         // persistence id
    const char* label;      // printed on the board
    const char* note;       // small second line on the drawing (may be empty)
    const char* prompt;     // wizard instruction
    bool continuous;        // expression pedal
    Target defaultTarget;   // default LOOPER layout
    float x, y, w, h;       // position on the drawing (0..1 units), seen from where the player stands
};

/** Area of the board's display on the drawing (not a control). */
struct BoardRect { float x, y, w, h; };
inline BoardRect boardDisplayArea() { return { 0.51f, 0.03f, 0.155f, 0.29f }; }

inline const BoardSlotInfo& boardSlotInfo (BoardSlot s)
{
    // The MkII as the player sees it standing behind it: three rows of switches with the
    // expression pedal at the right end.
    //   back row:   BANK UP, FUNCTION 1, FUNCTION 2, display, (PEDAL 2 jack)
    //   middle row: BANK DOWN, STOMP, MODULATION, DELAY, REVERB
    //   front row:  A, B, C, D, TAP (hold for tuner)
    // Pedal column: the toe switch at the far (toe) end, the pedal in its wah position and
    // the pedal in its volume position (the toe switch flips it; each sends its own CC).
    constexpr float c0 = 0.00f, c1 = 0.17f, c2 = 0.34f, c3 = 0.51f, c4 = 0.68f, w = 0.155f;
    constexpr float back = 0.03f, mid = 0.35f, front = 0.67f, h = 0.29f;
    constexpr float px = 0.85f, pw = 0.15f;
    static const BoardSlotInfo infos[kNumBoardSlots] = {
        { "bankUp",      "BANK \xe2\x96\xb2", "", "Press BANK \xe2\x96\xb2 (bank up)",   false, Target::action (Action::PageSwitchesUp),   c0, back,  w, h },
        { "bankDown",    "BANK \xe2\x96\xbc", "", "Press BANK \xe2\x96\xbc (bank down)", false, Target::action (Action::PageSwitchesDown), c0, mid,   w, h },
        { "function1",   "FUNCTION 1",        "", "Press FUNCTION 1",                    false, Target::action (Action::AddTrack),        c1, back,  w, h },
        { "function2",   "FUNCTION 2",        "", "Press FUNCTION 2",                    false, Target::action (Action::ToggleBoardMode), c2, back,  w, h },
        { "stomp",       "STOMP",             "", "Press STOMP",                         false, Target::action (Action::StompSwitch),     c1, mid,   w, h },
        { "modulation",  "MODULATION",        "", "Press MODULATION",                    false, Target::action (Action::StompSwitch),     c2, mid,   w, h },
        { "delay",       "DELAY",             "", "Press DELAY",                         false, Target::action (Action::StompSwitch),     c3, mid,   w, h },
        { "reverb",      "REVERB",            "", "Press REVERB",                        false, Target::action (Action::StompSwitch),     c4, mid,   w, h },
        { "a",           "A",                 "", "Press A",                             false, Target::action (Action::CycleTrack1),     c0, front, w, h },
        { "b",           "B",                 "", "Press B",                             false, Target::action (Action::CycleTrack2),     c1, front, w, h },
        { "c",           "C",                 "", "Press C",                             false, Target::action (Action::CycleTrack3),     c2, front, w, h },
        { "d",           "D",                 "", "Press D",                             false, Target::action (Action::CycleTrack4),     c3, front, w, h },
        { "tap",         "TAP",               "hold for tuner", "Press TAP (a short press, not a hold)", false, Target::action (Action::PlayStopAll), c4, front, w, h },
        { "expression",  "PEDAL",             "wah position", "Rock the expression pedal",       true,  Target::continuous (Continuous::LivePedal), px, mid, pw, h },
        { "toe",         "TOE SWITCH",        "", "Press the toe switch (push the pedal fully forward)", false, Target::action (Action::TogglePedalMode), px, back, pw, h },
        { "expression2", "PEDAL",             "volume position", "Rock the pedal again (the toe switch switched it to its other position). If both positions send the same CC, press Skip.",
                                                                                         true,  Target::continuous (Continuous::LivePedal), px, front, pw, h },
        { "expressionJack", "PEDAL 2",        "ext. jack", "Rock a pedal plugged into the PEDAL 2 jack (none plugged in: press Skip)",
                                                                                         true,  Target::continuous (Continuous::SelectedTrackVolume), c4, back, w, h },
    };
    return infos[(int) s];
}

inline Target defaultBoardTarget (BoardSlot slot, BoardMode mode) noexcept
{
    if (mode == BoardMode::Loop)
        return boardSlotInfo (slot).defaultTarget;

    // PEDALBOARD: twelve stompboxes / pedal targets (BoardStomps::defaultFor), FUNCTION 2 back to LOOPER
    switch (slot)
    {
        case BoardSlot::A:
        case BoardSlot::B:
        case BoardSlot::C:
        case BoardSlot::D:
        case BoardSlot::Stomp:
        case BoardSlot::Modulation:
        case BoardSlot::Delay:
        case BoardSlot::Reverb:
        case BoardSlot::BankUp:
        case BoardSlot::BankDown:
        case BoardSlot::Function1:
        case BoardSlot::Tap:        return Target::action (Action::StompSwitch);
        case BoardSlot::Function2:
        case BoardSlot::ToeSwitch:
        case BoardSlot::ExpressionPedal:
        case BoardSlot::ExpressionPedal2:
        case BoardSlot::ExpressionJack: return boardSlotInfo (slot).defaultTarget;
        case BoardSlot::None:
        case BoardSlot::Count: break;
    }
    return {};
}

/** The 600 ms hold action of a momentary switch (Action::Count = none). */
inline Action defaultBoardHold (BoardSlot slot, BoardMode mode) noexcept
{
    if (slot == BoardSlot::Tap) return Action::ShowTuner;
    // both modes: HOLD STOMP / MODULATION / DELAY / REVERB recalls preset 1-4 of the page
    if (slot >= BoardSlot::Stomp && slot <= BoardSlot::Reverb)
        return (Action) ((int) Action::PagePreset1 + (int) slot - (int) BoardSlot::Stomp);
    if (mode == BoardMode::Loop)
    {
        if (slot == BoardSlot::Function2) return Action::ToggleSceneSwitch;   // LOOPER: scene switch at loop end / immediately
        if (slot == BoardSlot::Function1) return Action::Undo;
        if (slot == BoardSlot::BankUp) return Action::ToggleSceneSwitch;   // 5.1.0: the scene switch, as HOLD FUNCTION 2
        if (slot == BoardSlot::BankDown) return Action::Redo;              // 5.1.0: redo the selected track's layer
        if (slot >= BoardSlot::A && slot <= BoardSlot::D)
            return (Action) ((int) Action::UndoTrack1 + (int) slot - (int) BoardSlot::A);
        return Action::Count;
    }
    // PEDALBOARD: HOLD FUNCTION 2 records / overdubs / closes the live track (FUNCTION 1 is the
    // WHAMMY), HOLD FUNCTION 1 undoes it, HOLD BANK steps the preset, HOLD TAP the tuner
    if (slot == BoardSlot::Function2) return Action::Cycle;
    if (slot == BoardSlot::Function1) return Action::UndoLive;
    if (slot == BoardSlot::BankUp) return Action::NextPreset;
    if (slot == BoardSlot::BankDown) return Action::PrevPreset;
    return Action::Count;   // A-D: no hold, their stompbox switches on the press
}

/** A switch whose hold is something other than taking its own press back (A-D in LOOPER:
    undo) or the tuner (TAP) fires its tap on release, and only if the hold did not fire:
    holding FUNCTION 1 (LOOPER) undoes without adding a track first, holding FUNCTION 2 flips the
    scene switch (LOOPER) or records (PEDALBOARD) without switching the mode, holding LOOPER
    BANK UP / DOWN flips the scene switch / redoes without paging A-D. A stompbox (or
    LOOPER TAP's stop / play all) with any hold waits
    for the release (Engine::handleMidi): holding a PEDALBOARD BANK switch steps the preset,
    FUNCTION 1 undoes and TAP opens the tuner without switching its effect. STOMP-REVERB
    (hold: preset 1-4 of the page, both modes) switch their effect, or in LOOPER launch their
    scene, on the release. */
inline bool tapWaitsForRelease (Action hold) noexcept
{
    return hold != Action::Count && hold != Action::ShowTuner && hold != Action::UndoLive
        && ! (hold >= Action::UndoTrack1 && hold <= Action::UndoTrack4);
}
} // namespace lm
