#pragma once

#include "MidiAction.h"

namespace lm
{
/** Line 6 FBV Shortboard MkII controls. LoopMind never hard-codes the CC numbers these
    send (they depend on the "FBV Control" settings); every slot is captured by MIDI learn.
    LoopMind also never drives the board's LEDs or display. */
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
    ExpressionPedal,
    ToeSwitch,
    ExpressionPedal2,   // the same pedal after the toe switch flipped the board to its other mode (Wah/Volume)
    Count
};

constexpr int kNumBoardSlots = (int) BoardSlot::Count;

enum class BoardMode : uint8_t { Loop, Fx };

inline BoardMode otherBoardMode (BoardMode mode) noexcept
{
    return mode == BoardMode::Loop ? BoardMode::Fx : BoardMode::Loop;
}

struct BoardSlotInfo
{
    const char* id;         // persistence id
    const char* label;      // printed on the board
    const char* note;       // small second line on the drawing (may be empty)
    const char* prompt;     // wizard instruction
    bool continuous;        // expression pedal
    Target defaultTarget;   // default looper layout
    float x, y, w, h;       // position on the drawing (0..1 units), seen from where the player stands
};

/** Area of the board's display on the drawing (not a control). */
struct BoardRect { float x, y, w, h; };
inline BoardRect boardDisplayArea() { return { 0.51f, 0.03f, 0.32f, 0.28f }; }

inline const BoardSlotInfo& boardSlotInfo (BoardSlot s)
{
    // The MkII as the player sees it standing behind it: three rows of switches with the
    // expression pedal at the right end.
    //   back row:   BANK UP, FUNCTION 1, FUNCTION 2, display
    //   middle row: BANK DOWN, STOMP, MODULATION, DELAY, REVERB
    //   front row:  A, B, C, D, TAP (hold for tuner)
    // Pedal column: the toe switch at the far (toe) end, the pedal as learned first, and the
    // pedal again in the mode the toe switch selects (Wah and Volume send their own CCs).
    constexpr float c0 = 0.00f, c1 = 0.17f, c2 = 0.34f, c3 = 0.51f, c4 = 0.68f, w = 0.155f;
    constexpr float back = 0.03f, mid = 0.35f, front = 0.67f, h = 0.29f;
    constexpr float px = 0.85f, pw = 0.15f;
    static const BoardSlotInfo infos[kNumBoardSlots] = {
        { "bankUp",      "BANK \xe2\x96\xb2", "", "Press BANK \xe2\x96\xb2 (bank up)",   false, Target::action (Action::PrevScene),       c0, back,  w, h },
        { "bankDown",    "BANK \xe2\x96\xbc", "", "Press BANK \xe2\x96\xbc (bank down)", false, Target::action (Action::NextScene),       c0, mid,   w, h },
        { "function1",   "FUNCTION 1",        "", "Press FUNCTION 1",                    false, Target::action (Action::Undo),            c1, back,  w, h },
        { "function2",   "FUNCTION 2",        "", "Press FUNCTION 2",                    false, Target::action (Action::ToggleBoardMode),            c2, back,  w, h },
        { "stomp",       "STOMP",             "", "Press STOMP",                         false, Target::action (Action::StopTrack),       c1, mid,   w, h },
        { "modulation",  "MODULATION",        "", "Press MODULATION",                    false, Target::action (Action::StopAll),         c2, mid,   w, h },
        { "delay",       "DELAY",             "", "Press DELAY",                         false, Target::action (Action::LaunchScene),     c3, mid,   w, h },
        { "reverb",      "REVERB",            "", "Press REVERB",                        false, Target::action (Action::ToggleMetronome), c4, mid,   w, h },
        { "a",           "A",                 "", "Press A",                             false, Target::action (Action::CycleTrack1),     c0, front, w, h },
        { "b",           "B",                 "", "Press B",                             false, Target::action (Action::CycleTrack2),     c1, front, w, h },
        { "c",           "C",                 "", "Press C",                             false, Target::action (Action::CycleTrack3),     c2, front, w, h },
        { "d",           "D",                 "", "Press D",                             false, Target::action (Action::CycleTrack4),     c3, front, w, h },
        { "tap",         "TAP",               "hold for tuner", "Press TAP (a short press, not a hold)", false, Target::action (Action::TapTempo), c4, front, w, h },
        { "expression",  "EXP PEDAL",         "first mode", "Rock the expression pedal",           true,  Target::continuous (Continuous::Expression), px, mid, pw, h },
        { "toe",         "TOE SWITCH",        "", "Press the toe switch (push the pedal fully forward)", false, Target::action (Action::ToggleExpressionTarget), px, back, pw, h },
        { "expression2", "EXP PEDAL",         "after toe switch", "Rock the pedal again (the toe switch switched it to its other mode). If both modes send the same CC, press Skip.",
                                                                                         true,  Target::continuous (Continuous::Expression), px, front, pw, h },
    };
    return infos[(int) s];
}
inline Target defaultBoardTarget (BoardSlot slot, BoardMode mode) noexcept
{
    if (mode == BoardMode::Loop)
        return boardSlotInfo (slot).defaultTarget;

    switch (slot)
    {
        case BoardSlot::A:          return Target::action (Action::RecallPreset1);
        case BoardSlot::B:          return Target::action (Action::RecallPreset2);
        case BoardSlot::C:          return Target::action (Action::RecallPreset3);
        case BoardSlot::D:          return Target::action (Action::RecallPreset4);
        case BoardSlot::BankUp:     return Target::action (Action::PrevPresetBank);
        case BoardSlot::BankDown:   return Target::action (Action::NextPresetBank);
        case BoardSlot::Function1:  return Target::action (Action::Cycle);
        case BoardSlot::Function2:  return Target::action (Action::ToggleBoardMode);
        case BoardSlot::Stomp:      return Target::action (Action::ToggleDrive);
        case BoardSlot::Modulation: return Target::action (Action::ToggleChorus);
        case BoardSlot::Delay:      return Target::action (Action::ToggleDelay);
        case BoardSlot::Reverb:     return Target::action (Action::ToggleReverb);
        case BoardSlot::Tap:        return Target::action (Action::TapDelay);
        case BoardSlot::ToeSwitch:  return Target::action (Action::ToggleFxExpression);
        case BoardSlot::ExpressionPedal:
        case BoardSlot::ExpressionPedal2: return Target::continuous (Continuous::FxExpression);
        case BoardSlot::None:
        case BoardSlot::Count: break;
    }
    return {};
}

inline Action defaultBoardHold (BoardSlot slot, BoardMode mode) noexcept
{
    if (slot == BoardSlot::Tap) return Action::ShowTuner;
    if (slot == BoardSlot::Function2) return Action::ToggleBoardOverlay;
    if (slot == BoardSlot::Function1) return mode == BoardMode::Loop ? Action::Redo : Action::Undo;
    if (mode == BoardMode::Loop && slot >= BoardSlot::A && slot <= BoardSlot::D)
        return (Action) ((int) Action::ClearTrack1 + (int) slot - (int) BoardSlot::A);
    return Action::Count;
}
} // namespace lm
