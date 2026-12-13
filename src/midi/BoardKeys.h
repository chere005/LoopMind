#pragma once

#include "FbvLoopMindProfile.h"
#include "MidiMapping.h"

#include <array>
#include <cstdint>

namespace lm
{
/** The computer keyboard as an FBV Shortboard MkII, for playing without the board plugged in.
    The keys copy the board's shape (player's view, pedal on the right):

        Back     Y  U  I              BANK UP, FUNCTION 1, FUNCTION 2
        Middle   H  J  K  L  ;        BANK DOWN, STOMP, MODULATION, DELAY, REVERB
        Front    N  M  ,  .  /        A, B, C, D, TAP
        Pedal    [  ]  '              pedal down / up, toe switch

    A key sends the message the slot's own binding listens for (a learned binding, else the
    built-in LoopMind profile CC), with 127 on press and 0 on release, so holds, the board view,
    the tuner and every mapping behave exactly as with the board. */
namespace BoardKeys
{
    struct Key { char key; BoardSlot slot; };

    inline constexpr Key kKeys[] {
        { 'Y', BoardSlot::BankUp },   { 'U', BoardSlot::Function1 }, { 'I', BoardSlot::Function2 },
        { 'H', BoardSlot::BankDown }, { 'J', BoardSlot::Stomp },     { 'K', BoardSlot::Modulation },
        { 'L', BoardSlot::Delay },    { ';', BoardSlot::Reverb },
        { 'N', BoardSlot::A },        { 'M', BoardSlot::B },         { ',', BoardSlot::C },
        { '.', BoardSlot::D },        { '/', BoardSlot::Tap },
        { '\'', BoardSlot::ToeSwitch },
    };
    constexpr char kPedalDown = '[';
    constexpr char kPedalUp = ']';
    constexpr int kPedalStep = 16;   // eight presses from heel to toe

    /** The slot a typed character plays (letters in either case), or None. */
    constexpr BoardSlot slotForKey (uint32_t character) noexcept
    {
        if (character >= 'a' && character <= 'z')
            character -= 'a' - 'A';
        for (const auto& k : kKeys)
            if ((uint32_t) (uint8_t) k.key == character)
                return k.slot;
        return BoardSlot::None;
    }

    /** The key for a slot, or 0. */
    constexpr char keyFor (BoardSlot slot) noexcept
    {
        for (const auto& k : kKeys)
            if (k.slot == slot)
                return k.key;
        if (slot == BoardSlot::ExpressionPedal || slot == BoardSlot::ExpressionPedal2)
            return kPedalUp;
        return 0;
    }

    /** The binding the board slot answers to now: its learned one, else the built-in CC. */
    inline MidiBinding bindingFor (const MidiMapping& mapping, BoardSlot slot) noexcept
    {
        if (const auto own = mapping.findBoardEntry (slot); own >= 0)
            if (const auto entry = mapping.getEntry (own); entry.valid && entry.binding.isValid())
                return entry.binding;
        return { MidiBinding::Type::CC, FbvLoopMindProfile::kChannel, FbvLoopMindProfile::ccFor (slot),
                 TriggerMode::Press };
    }

    /** Write the raw message for `binding` at `value` (0..127) into `out`; returns its size
        (0 when there is nothing to send: a program change on release, MMC). */
    inline int message (const MidiBinding& binding, int value, uint8_t (&out)[3]) noexcept
    {
        const auto channel = (uint8_t) ((binding.channel > 0 ? binding.channel - 1 : 0) & 0x0f);
        const auto v = (uint8_t) (value < 0 ? 0 : value > 127 ? 127 : value);
        switch (binding.type)
        {
            case MidiBinding::Type::CC:      out[0] = (uint8_t) (0xb0 | channel); out[1] = binding.number; out[2] = v; return 3;
            case MidiBinding::Type::Note:    out[0] = (uint8_t) (0x90 | channel); out[1] = binding.number; out[2] = v; return 3;
            case MidiBinding::Type::Program: if (v == 0) return 0;
                                             out[0] = (uint8_t) (0xc0 | channel); out[1] = binding.number; return 2;
            case MidiBinding::Type::Mmc:
            case MidiBinding::Type::None:    return 0;
        }
        return 0;
    }

    /** A click or key on a board switch, sent as the switch itself would send it, so one click is
        one press whatever the switch was learned as. A momentary binding sends 127 on the press and
        0 on the release (the engine keeps its 600 ms holds and its taps on the release). A toggle CC
        (TriggerMode::AnyChange: every message is a press) sends one message per press, 127 and 0
        on alternate presses like the board's toggle switch, and nothing on the release; a release
        sent as a message would be a second press and switch the effect straight back.
        Message thread (or any one thread); remembers the toggle switches' last value. */
    class Switches
    {
    public:
        /** The message for `slot` going down (`down`) or up under `binding`; returns its size
            (0: nothing to send). */
        int message (BoardSlot slot, const MidiBinding& binding, bool down, uint8_t (&out)[3]) noexcept
        {
            if (binding.type == MidiBinding::Type::CC && binding.mode == TriggerMode::AnyChange)
            {
                if (! down)
                    return 0;
                auto& value = high[(size_t) slot < high.size() ? (size_t) slot : 0];
                value = ! value;
                return BoardKeys::message (binding, value ? 127 : 0, out);
            }
            return BoardKeys::message (binding, down ? 127 : 0, out);
        }

    private:
        std::array<bool, (size_t) kNumBoardSlots> high {};
    };

    /** The pedal slot that is live: the wah position (CC34) or the volume position (CC35). */
    constexpr BoardSlot pedalSlot (bool wah) noexcept
    {
        return wah ? BoardSlot::ExpressionPedal : BoardSlot::ExpressionPedal2;
    }
} // namespace BoardKeys
} // namespace lm
