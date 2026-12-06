#pragma once

#include "FbvShortboard.h"
#include "../engine/MixerFx.h"

#include <juce_core/juce_core.h>
#include <array>

namespace lm
{
/** What a board switch does in a mode when its action is Action::StompSwitch.

    A stomp code names one slot of the live track's chain or a pedal target: 0..15 are the
    track chain's fixed slots (TrackSlot: Whammy, Wah, Auto-Funk, Compressor, Drive 1, Drive 2,
    Amp, Cab, EQ 1, EQ 2, Phaser, Chorus, Tremolo, Delay, Room, Reverb), 16..19 the track's user
    plugin inserts 1-4, 20..23 the pedal targets (PedalAim: WAH, WHAMMY, GAIN, DLY TIME: the
    switch aims the pedal's WAH position, Action::AimPedal*), -1 nothing. Each board mode has
    its own table: in LOOPER the four "quick" switches (STOMP / MODULATION / DELAY / REVERB), in
    PEDALBOARD every footswitch but FUNCTION 2. The tables live in the engine (atomics, read on
    the audio thread) and are saved in the app settings by id ("drive1", "plugin2",
    "pedalGain", "none"). */
namespace BoardStomps
{
    constexpr int kNone = -1;
    constexpr int kPluginBase = kTrackChainSize;
    constexpr int kNumPlugins = 4;
    constexpr int kPedalBase = kPluginBase + kNumPlugins;
    constexpr int kCount = kPedalBase + kNumPedalAims;

    using Table = std::array<std::array<int, kNumBoardSlots>, 2>;   // [BoardMode][BoardSlot]

    inline bool isPlugin (int code) noexcept { return code >= kPluginBase && code < kPedalBase; }
    inline bool isChain (int code) noexcept { return code >= 0 && code < kPluginBase; }
    inline bool isPedal (int code) noexcept { return code >= kPedalBase && code < kCount; }

    inline PedalAim pedalAim (int code) noexcept { return (PedalAim) juce::jlimit (0, kNumPedalAims - 1, code - kPedalBase); }
    inline int pedalCode (PedalAim aim) noexcept { return kPedalBase + (int) aim; }

    /** The chain slot's effect type and which instance of it (Drive 2 = Drive #1). */
    inline FxType chainType (int code) noexcept { return trackChainOrder()[(size_t) juce::jlimit (0, kTrackChainSize - 1, code)]; }
    inline int chainInstance (int code) noexcept { return code == TrackSlot::Drive2 || code == TrackSlot::Eq2 ? 1 : 0; }

    /** The chain slot a pedal target plays: GAIN = Drive 1, DLY TIME = Delay. */
    inline int pedalEffect (PedalAim aim) noexcept
    {
        switch (aim)
        {
            case PedalAim::Wah:       return TrackSlot::Wah;
            case PedalAim::Whammy:    return TrackSlot::Whammy;
            case PedalAim::Gain:      return TrackSlot::Drive1;
            case PedalAim::DelayTime: return TrackSlot::Delay;
            case PedalAim::Count:     break;
        }
        return kNone;
    }

    /** The parameter of pedalEffect() the pedal moves. */
    inline int pedalParameter (PedalAim aim) noexcept
    {
        switch (aim)
        {
            case PedalAim::Wah:       return 0;
            case PedalAim::Whammy:    return WhammyParam::Pedal;
            case PedalAim::Gain:      return DriveParam::Drive;
            case PedalAim::DelayTime: return DelayParam::Time;
            case PedalAim::Count:     break;
        }
        return 0;
    }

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
        static const char* const pedalIds[kNumPedalAims] = { "pedalWah", "pedalWhammy", "pedalGain", "pedalDelayTime" };
        if (isChain (code))
            return ids[code];
        if (isPlugin (code))
            return "plugin" + juce::String (code - kPluginBase + 1);
        if (isPedal (code))
            return pedalIds[code - kPedalBase];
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

    /** "Drive 1", "EQ 2", "Plugin 3", "Pedal: Gain", "-". */
    inline juce::String name (int code)
    {
        if (isPlugin (code))
            return "Plugin " + juce::String (code - kPluginBase + 1);
        if (isPedal (code))
        {
            static const char* const names[kNumPedalAims] = { "Pedal: Wah", "Pedal: Whammy", "Pedal: Gain (Drive 1)", "Pedal: Delay time" };
            return names[code - kPedalBase];
        }
        if (! isChain (code))
            return "-";
        const auto type = chainType (code);
        if (type == FxType::Drive)
            return "Drive " + juce::String (chainInstance (code) + 1);
        if (type == FxType::Eq)
            return "EQ " + juce::String (chainInstance (code) + 1);
        return fxTypeInfo (type).name;
    }

    /** The sticker on the switch, as on the Logic pedalboard: "DRIVE 1", "TREM", "AUTO FUNK",
        "GAIN", "DLY TIME"; plugin inserts "PLUGIN 2"; nothing "-". */
    inline juce::String sticker (int code)
    {
        if (isPedal (code))
            return pedalAimLabel (pedalAim (code));
        if (! isChain (code))
            return name (code).toUpperCase();
        switch (code)
        {
            case TrackSlot::Whammy:     return "WHAMMY";
            case TrackSlot::Wah:        return "WAH LATCH";
            case TrackSlot::AutoFunk:   return "AUTO FUNK";
            case TrackSlot::Compressor: return "COMP";
            case TrackSlot::Tremolo:    return "TREM";
            default:                    return name (code).toUpperCase();
        }
    }

    /** The switches whose (default) action is Action::StompSwitch in a mode: LOOPER's four
        quick switches; in PEDALBOARD all but FUNCTION 2 (the mode switch, hold = record). */
    inline bool isStompSlot (BoardMode mode, BoardSlot slot) noexcept
    {
        const bool quick = slot >= BoardSlot::Stomp && slot <= BoardSlot::Reverb;
        if (mode == BoardMode::Loop)
            return quick;
        return quick || (slot >= BoardSlot::A && slot <= BoardSlot::D) || slot == BoardSlot::BankUp || slot == BoardSlot::BankDown
            || slot == BoardSlot::Function1 || slot == BoardSlot::Tap;
    }

    /** The PEDALBOARD stomp switches as the board lays them out: back row (BANK UP, FUNCTION 1;
        FUNCTION 2 is the mode switch), middle row, front row. */
    inline constexpr std::array<BoardSlot, 12> kPedalboardSlots {
        BoardSlot::BankUp, BoardSlot::Function1,
        BoardSlot::BankDown, BoardSlot::Stomp, BoardSlot::Modulation, BoardSlot::Delay, BoardSlot::Reverb,
        BoardSlot::A, BoardSlot::B, BoardSlot::C, BoardSlot::D, BoardSlot::Tap };
    inline constexpr std::array<BoardSlot, 4> kQuickSlots { BoardSlot::Stomp, BoardSlot::Modulation, BoardSlot::Delay, BoardSlot::Reverb };

    /** The PEDALBOARD defaults of LoopMind 1.0.2-1.1.0 (settings saved without a layout):
        A Drive 1, B Drive 2, C Phaser, D Tremolo, STOMP Comp, MODULATION Chorus, DELAY Delay,
        REVERB Reverb, BANK UP Auto-Funk, BANK DOWN Whammy. Only for the migration. */
    inline int legacyPedalboardDefault (BoardSlot slot) noexcept
    {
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

    /** Defaults. LOOPER quick switches: Drive 1, Drive 2, Delay, Reverb. PEDALBOARD: the
        player's Logic Pro pedalboard on the same board (docs/DESIGN.md):
            back row    BANK UP GAIN (pedal target)   FUNCTION 1 WHAMMY (pedal target)
            middle row  BANK DOWN DLY TIME (pedal target)  STOMP Tremolo  MODULATION Chorus
                        DELAY Delay  REVERB Reverb
            front row   A Auto-Funk  B Phaser  C Comp  D Drive 2  TAP Drive 1
        The wah is the pedal's own WAH position (toe switch); Amp / Cab / EQ / Room stay set by
        the preset. */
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
            case BoardSlot::BankUp:     return pedalCode (PedalAim::Gain);
            case BoardSlot::Function1:  return pedalCode (PedalAim::Whammy);
            case BoardSlot::BankDown:   return pedalCode (PedalAim::DelayTime);
            case BoardSlot::Stomp:      return TrackSlot::Tremolo;
            case BoardSlot::Modulation: return TrackSlot::Chorus;
            case BoardSlot::Delay:      return TrackSlot::Delay;
            case BoardSlot::Reverb:     return TrackSlot::Reverb;
            case BoardSlot::A:          return TrackSlot::AutoFunk;
            case BoardSlot::B:          return TrackSlot::Phaser;
            case BoardSlot::C:          return TrackSlot::Compressor;
            case BoardSlot::D:          return TrackSlot::Drive2;
            case BoardSlot::Tap:        return TrackSlot::Drive1;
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

    /** The settings' "layout": "logic" = the Logic-pedalboard defaults (LoopMind 1.2). */
    inline constexpr const char* kLayoutId = "logic";

    /** Settings form: { "layout": "logic", "looper": { "stomp": "drive1", ... },
        "pedalboard": { "a": "autoFunk", "bankUp": "pedalGain", ... } }. */
    inline juce::var toVar (const Table& table)
    {
        auto* root = new juce::DynamicObject();
        root->setProperty ("layout", kLayoutId);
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

    /** Missing entries keep their defaults. Settings saved before the Logic layout (no
        "layout"): a PEDALBOARD switch still on its 1.1.0 default takes the new default, an
        edited one is kept. */
    inline Table fromVar (const juce::var& v)
    {
        auto table = defaults();
        const bool beforeLogicLayout = v.getProperty ("layout", "").toString() != kLayoutId;
        for (int m = 0; m < 2; ++m)
        {
            const auto modeObject = v.getProperty (m == 0 ? "looper" : "pedalboard", {});
            for (int s = 0; s < kNumBoardSlots; ++s)
            {
                const auto slot = (BoardSlot) s;
                const juce::Identifier key (boardSlotInfo (slot).id);
                if (! isStompSlot ((BoardMode) m, slot) || ! modeObject.hasProperty (key))
                    continue;
                const auto code = fromId (modeObject.getProperty (key, {}).toString());
                if (beforeLogicLayout && m == (int) BoardMode::Pedalboard && code == legacyPedalboardDefault (slot))
                    continue;   // the 1.1.0 default: the new one
                table[(size_t) m][(size_t) s] = code;
            }
        }
        return table;
    }
} // namespace BoardStomps
} // namespace lm
