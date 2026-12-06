#pragma once

#include "FbvShortboard.h"
#include "../engine/MixerFx.h"

#include <juce_core/juce_core.h>
#include <array>

namespace lm
{
/** Which effect a board switch turns on and off (Action::StompSwitch).

    A stomp code names one slot of the live track's chain: 0..15 are the track chain's fixed
    slots (TrackSlot: Whammy, Wah, Auto-Funk, Compressor, Drive 1, Drive 2, Amp, Cab, EQ 1,
    EQ 2, Phaser, Chorus, Tremolo, Delay, Room, Reverb), 16..19 the track's user plugin
    inserts 1-4, -1 nothing. Each board mode has its own table: in LOOPER the four "quick"
    switches (STOMP / MODULATION / DELAY / REVERB), in PEDALBOARD every footswitch but
    FUNCTION 1 / 2 and TAP. The tables live in the engine (atomics, read on the audio thread)
    and are saved in the app settings by id ("drive1", "plugin2", "none"). */
namespace BoardStomps
{
    constexpr int kNone = -1;
    constexpr int kPluginBase = kTrackChainSize;
    constexpr int kNumPlugins = 4;
    constexpr int kCount = kPluginBase + kNumPlugins;

    using Table = std::array<std::array<int, kNumBoardSlots>, 2>;   // [BoardMode][BoardSlot]

    inline bool isPlugin (int code) noexcept { return code >= kPluginBase && code < kCount; }
    inline bool isChain (int code) noexcept { return code >= 0 && code < kPluginBase; }

    /** The chain slot's effect type and which instance of it (Drive 2 = Drive #1). */
    inline FxType chainType (int code) noexcept { return trackChainOrder()[(size_t) juce::jlimit (0, kTrackChainSize - 1, code)]; }
    inline int chainInstance (int code) noexcept { return code == TrackSlot::Drive2 || code == TrackSlot::Eq2 ? 1 : 0; }

    /** Chain slot of (type, instance), or kNone. */
    inline int chainCode (FxType type, int instance) noexcept
    {
        for (int code = 0; code < kTrackChainSize; ++code)
            if (chainType (code) == type && chainInstance (code) == instance)
                return code;
        return kNone;
    }

    inline juce::String id (int code)
    {
        static const char* const ids[kTrackChainSize] = { "whammy", "wah", "autoFunk", "compressor", "drive1", "drive2", "amp", "cab",
                                                          "eq1", "eq2", "phaser", "chorus", "tremolo", "delay", "room", "reverb" };
        if (isChain (code))
            return ids[code];
        if (isPlugin (code))
            return "plugin" + juce::String (code - kPluginBase + 1);
        return "none";
    }

    /** kNone for "none" and anything unknown. */
    inline int fromId (const juce::String& text)
    {
        for (int code = 0; code < kCount; ++code)
            if (text == id (code))
                return code;
        return kNone;
    }

    /** "Drive 1", "EQ 2", "Plugin 3", "-". */
    inline juce::String name (int code)
    {
        if (isPlugin (code))
            return "Plugin " + juce::String (code - kPluginBase + 1);
        if (! isChain (code))
            return "-";
        const auto type = chainType (code);
        if (type == FxType::Drive)
            return "Drive " + juce::String (chainInstance (code) + 1);
        if (type == FxType::Eq)
            return "EQ " + juce::String (chainInstance (code) + 1);
        return fxTypeInfo (type).name;
    }

    /** The switches whose (default) action is Action::StompSwitch in a mode: LOOPER's four
        quick switches, PEDALBOARD's ten stompbox switches. */
    inline bool isStompSlot (BoardMode mode, BoardSlot slot) noexcept
    {
        const bool quick = slot >= BoardSlot::Stomp && slot <= BoardSlot::Reverb;
        if (mode == BoardMode::Loop)
            return quick;
        return quick || (slot >= BoardSlot::A && slot <= BoardSlot::D) || slot == BoardSlot::BankUp || slot == BoardSlot::BankDown;
    }

    /** The PEDALBOARD switches in the order the screen lists them. */
    inline constexpr std::array<BoardSlot, 10> kPedalboardSlots {
        BoardSlot::A, BoardSlot::B, BoardSlot::C, BoardSlot::D, BoardSlot::Stomp, BoardSlot::Modulation,
        BoardSlot::Delay, BoardSlot::Reverb, BoardSlot::BankUp, BoardSlot::BankDown };
    inline constexpr std::array<BoardSlot, 4> kQuickSlots { BoardSlot::Stomp, BoardSlot::Modulation, BoardSlot::Delay, BoardSlot::Reverb };

    /** Defaults. LOOPER quick switches: Drive 1, Drive 2, Delay, Reverb. PEDALBOARD: the most
        played effects, one per switch: A Drive 1, B Drive 2, C Phaser, D Tremolo, STOMP Comp,
        MODULATION Chorus, DELAY Delay, REVERB Reverb, BANK UP Auto-Funk, BANK DOWN Whammy (the
        wah is on the toe switch, Amp / Cab / EQ / Room stay set by the preset). */
    inline int defaultFor (BoardMode mode, BoardSlot slot) noexcept
    {
        if (mode == BoardMode::Loop)
        {
            switch (slot)
            {
                case BoardSlot::Stomp:      return TrackSlot::Drive1;
                case BoardSlot::Modulation: return TrackSlot::Drive2;
                case BoardSlot::Delay:      return TrackSlot::Delay;
                case BoardSlot::Reverb:     return TrackSlot::Reverb;
                default:                    return kNone;
            }
        }
        switch (slot)
        {
            case BoardSlot::A:          return TrackSlot::Drive1;
            case BoardSlot::B:          return TrackSlot::Drive2;
            case BoardSlot::C:          return TrackSlot::Phaser;
            case BoardSlot::D:          return TrackSlot::Tremolo;
            case BoardSlot::Stomp:      return TrackSlot::Compressor;
            case BoardSlot::Modulation: return TrackSlot::Chorus;
            case BoardSlot::Delay:      return TrackSlot::Delay;
            case BoardSlot::Reverb:     return TrackSlot::Reverb;
            case BoardSlot::BankUp:     return TrackSlot::AutoFunk;
            case BoardSlot::BankDown:   return TrackSlot::Whammy;
            default:                    return kNone;
        }
    }

    inline Table defaults() noexcept
    {
        Table table {};
        for (int m = 0; m < 2; ++m)
            for (int s = 0; s < kNumBoardSlots; ++s)
                table[(size_t) m][(size_t) s] = defaultFor ((BoardMode) m, (BoardSlot) s);
        return table;
    }

    /** Settings form: { "looper": { "stomp": "drive1", ... }, "pedalboard": { "a": "drive1", ... } }. */
    inline juce::var toVar (const Table& table)
    {
        auto* root = new juce::DynamicObject();
        for (int m = 0; m < 2; ++m)
        {
            auto* modeObject = new juce::DynamicObject();
            for (int s = 0; s < kNumBoardSlots; ++s)
                if (isStompSlot ((BoardMode) m, (BoardSlot) s))
                    modeObject->setProperty (boardSlotInfo ((BoardSlot) s).id, id (table[(size_t) m][(size_t) s]));
            root->setProperty (m == 0 ? "looper" : "pedalboard", juce::var (modeObject));
        }
        return juce::var (root);
    }

    /** Missing entries keep their defaults. */
    inline Table fromVar (const juce::var& v)
    {
        auto table = defaults();
        for (int m = 0; m < 2; ++m)
        {
            const auto modeObject = v.getProperty (m == 0 ? "looper" : "pedalboard", {});
            for (int s = 0; s < kNumBoardSlots; ++s)
            {
                const juce::Identifier key (boardSlotInfo ((BoardSlot) s).id);
                if (isStompSlot ((BoardMode) m, (BoardSlot) s) && modeObject.hasProperty (key))
                    table[(size_t) m][(size_t) s] = fromId (modeObject.getProperty (key, {}).toString());
            }
        }
        return table;
    }
} // namespace BoardStomps
} // namespace lm
