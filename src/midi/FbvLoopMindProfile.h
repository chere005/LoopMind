#pragma once

#include "FbvShortboard.h"

#include <cstddef>
#include <cstdint>

namespace lm
{
/** The built-in "LoopMind" board profile.

    Load the LoopMind preset into the FBV Shortboard MkII with Line 6 FBV Control (see
    tools/fbv/LoopMind-profile.md): every switch then sends MIDI CC on channel 1, USB port 1,
    Switch Mode = Momentary (127 on press, 0 on release), and the pedals send 0..127. These
    bindings are active for every board slot that has no learned binding of its own, so the
    board works on first launch with no setup.

        Control                     CC
        FUNCTION 1                  20
        FUNCTION 2                  21
        BANK UP                     22
        BANK DOWN                   23
        STOMP                       24
        MODULATION                  25
        DELAY                       26
        REVERB                      27
        A                           28
        B                           29
        C                           30
        D                           31
        TAP                         32
        TOE SWITCH                  33
        PEDAL (wah position)        34
        PEDAL (volume position)     35
        PEDAL 2 (ext. jack)         36
*/
namespace FbvLoopMindProfile
{
    constexpr uint8_t kChannel = 1;
    constexpr uint8_t kFirstCc = 20;
    constexpr uint8_t kLastCc = 36;

    struct Row { BoardSlot slot; uint8_t cc; const char* control; };

    inline constexpr Row kRows[] {
        { BoardSlot::Function1,        20, "FUNCTION 1" },
        { BoardSlot::Function2,        21, "FUNCTION 2" },
        { BoardSlot::BankUp,           22, "BANK UP" },
        { BoardSlot::BankDown,         23, "BANK DOWN" },
        { BoardSlot::Stomp,            24, "STOMP" },
        { BoardSlot::Modulation,       25, "MODULATION" },
        { BoardSlot::Delay,            26, "DELAY" },
        { BoardSlot::Reverb,           27, "REVERB" },
        { BoardSlot::A,                28, "A" },
        { BoardSlot::B,                29, "B" },
        { BoardSlot::C,                30, "C" },
        { BoardSlot::D,                31, "D" },
        { BoardSlot::Tap,              32, "TAP" },
        { BoardSlot::ToeSwitch,        33, "TOE SWITCH" },
        { BoardSlot::ExpressionPedal,  34, "PEDAL (wah position)" },
        { BoardSlot::ExpressionPedal2, 35, "PEDAL (volume position)" },
        { BoardSlot::ExpressionJack,   36, "PEDAL 2 (ext. jack)" },
    };

    static_assert (sizeof (kRows) / sizeof (kRows[0]) == (std::size_t) kNumBoardSlots, "one CC per board slot");

    /** The CC a slot sends with the LoopMind preset. */
    constexpr uint8_t ccFor (BoardSlot slot) noexcept
    {
        for (const auto& row : kRows)
            if (row.slot == slot)
                return row.cc;
        return 0;
    }

    /** The slot a CC on `channel` (1..16) belongs to, or BoardSlot::None. */
    constexpr BoardSlot slotFor (int channel, int cc) noexcept
    {
        if (channel != kChannel)
            return BoardSlot::None;
        for (const auto& row : kRows)
            if (row.cc == cc)
                return row.slot;
        return BoardSlot::None;
    }
} // namespace FbvLoopMindProfile
} // namespace lm
