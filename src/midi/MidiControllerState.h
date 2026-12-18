#pragma once

#include <array>
#include <cstdint>

namespace lm
{
/** A controller message at its resting value (volume 100, balance and pan 64, expression 127, pitch
    bend centred, anything else 0): a take that starts with it there needs no record of it. */
inline bool midiControlAtRest (const uint8_t* data, int size) noexcept
{
    if (data == nullptr || size < 2)
        return true;
    const auto status = data[0] & 0xf0;
    if (status == 0xe0)
        return size >= 3 && data[1] == 0 && data[2] == 64;
    if (status == 0xd0)
        return data[1] == 0;
    if (status == 0xb0 && size >= 3)
    {
        switch (data[1])
        {
            case 7:  return data[2] == 100;
            case 8:
            case 10: return data[2] == 64;
            case 11: return data[2] == 127;
            default: return data[2] == 0;
        }
    }
    return true;
}

/** The controllers an instrument was last sent, per channel: CC 0-119, pitch bend and channel
    pressure. A take that starts while one is away from rest (a sustain pedal already down) records
    it at its first sample (docs/DESIGN.md "MIDI editing"). No allocation: the audio thread keeps one
    per instrument. */
struct MidiControllerState
{
    static constexpr uint8_t kUnset = 0xff;
    std::array<std::array<uint8_t, 120>, 16> cc {};
    std::array<std::array<uint8_t, 2>, 16> bend {};   // lsb, msb (msb kUnset: never sent)
    std::array<uint8_t, 16> pressure {};
    uint16_t channels = 0;                             // channels with anything set

    MidiControllerState() noexcept { reset(); }

    void reset() noexcept
    {
        for (int ch = 0; ch < 16; ++ch)
            resetChannel (ch);
    }

    void resetChannel (int ch) noexcept
    {
        cc[(size_t) ch].fill (kUnset);
        bend[(size_t) ch] = { 0, kUnset };
        pressure[(size_t) ch] = kUnset;
        channels = (uint16_t) (channels & ~(1u << ch));
    }

    void update (const uint8_t* data, int size) noexcept
    {
        if (data == nullptr || size < 2)
            return;
        const auto status = data[0] & 0xf0;
        const auto ch = data[0] & 0x0f;
        if (status == 0xb0 && size >= 3)
        {
            if (data[1] == 121)
            {
                resetChannel (ch);   // reset all controllers
                return;
            }
            if (data[1] >= 120)
                return;
            cc[(size_t) ch][data[1]] = data[2] & 0x7f;
        }
        else if (status == 0xe0 && size >= 3)
            bend[(size_t) ch] = { (uint8_t) (data[1] & 0x7f), (uint8_t) (data[2] & 0x7f) };
        else if (status == 0xd0)
            pressure[(size_t) ch] = data[1] & 0x7f;
        else
            return;
        channels = (uint16_t) (channels | (1u << ch));
    }

    /** `f (data, size)` for every controller set and away from rest. */
    template <typename F>
    void forEachAway (F&& f) const noexcept
    {
        for (int ch = 0; ch < 16; ++ch)
        {
            if ((channels & (1u << ch)) == 0)
                continue;
            for (int n = 0; n < 120; ++n)
                if (const auto v = cc[(size_t) ch][(size_t) n]; v != kUnset)
                {
                    const uint8_t m[3] { (uint8_t) (0xb0 | ch), (uint8_t) n, v };
                    if (! midiControlAtRest (m, 3))
                        f (m, 3);
                }
            if (const auto& b = bend[(size_t) ch]; b[1] != kUnset)
            {
                const uint8_t m[3] { (uint8_t) (0xe0 | ch), b[0], b[1] };
                if (! midiControlAtRest (m, 3))
                    f (m, 3);
            }
            if (const auto p = pressure[(size_t) ch]; p != kUnset)
            {
                const uint8_t m[2] { (uint8_t) (0xd0 | ch), p };
                if (! midiControlAtRest (m, 2))
                    f (m, 2);
            }
        }
    }
};
} // namespace lm
