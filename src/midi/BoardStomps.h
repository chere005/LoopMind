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
    switch aims the pedal's WAH position, Action::AimPedal*), 24..27 presets 1-4 of the preset
    page, 28..31 scenes 1-4, -1 nothing. Each board mode has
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
    /** 24..27: recall preset 1-4 of the preset page on the live track (BoardController::presetPage:
        the page of the preset list, factory then user, that the live track's preset is on). */
    constexpr int kPresetBase = kPedalBase + kNumPedalAims;
    constexpr int kNumPresetSwitches = 4;
    constexpr int kSceneBase = kPresetBase + kNumPresetSwitches;
    constexpr int kCount = kSceneBase + 4;

    using Table = std::array<std::array<int, kNumBoardSlots>, 2>;   // [BoardMode][BoardSlot]

    inline bool isPlugin (int code) noexcept { return code >= kPluginBase && code < kPedalBase; }
    inline bool isChain (int code) noexcept { return code >= 0 && code < kPluginBase; }
    inline bool isPedal (int code) noexcept { return code >= kPedalBase && code < kPresetBase; }
    inline bool isPreset (int code) noexcept { return code >= kPresetBase && code < kSceneBase; }
    inline bool isScene (int code) noexcept { return code >= kSceneBase && code < kCount; }
    inline int sceneIndex (int code) noexcept { return code - kSceneBase; }
    inline int sceneCode (int scene) noexcept { return kSceneBase + scene; }
    /** 0..3: which of the page's four presets a preset code recalls. */
    inline int presetSlot (int code) noexcept { return juce::jlimit (0, kNumPresetSwitches - 1, code - kPresetBase); }
    inline int presetCode (int pageSlot) noexcept { return kPresetBase + juce::jlimit (0, kNumPresetSwitches - 1, pageSlot); }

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
        if (isPreset (code))
            return "preset" + juce::String (presetSlot (code) + 1);
        if (isScene (code))
            return "scene" + juce::String (sceneIndex (code) + 1);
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

    /** "Drive 1", "EQ 2", "Plugin 3", "Pedal: Gain", "Preset 2", "-". */
    inline juce::String name (int code)
    {
        if (isScene (code))
            return "Scene " + juce::String (sceneIndex (code) + 1);
        if (isPreset (code))
            return "Preset " + juce::String (presetSlot (code) + 1);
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

    /** LOOPER's quick switches of LoopMind 1.0.2-1.7.0 (STOMP Drive 1, MODULATION Drive 2, DELAY
        Delay, REVERB Reverb). Only for the migration to the preset switches. */
    inline int legacyLooperDefault (BoardSlot slot) noexcept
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

    /** Defaults. LOOPER quick switches launch scenes 1-4. PEDALBOARD: the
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
            return isStompSlot (mode, slot) ? sceneCode ((int) slot - (int) BoardSlot::Stomp) : kNone;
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

    /** The settings' "layout": "logic-scenes" for direct scenes, "logic-presets" = the Logic-pedalboard defaults and LOOPER's preset
        switches (LoopMind 1.8); "logic" = the Logic-pedalboard defaults with LOOPER's four quick
        effects (LoopMind 1.2-1.7); none = LoopMind 1.1.0 and older. */
    inline constexpr const char* kLayoutId = "logic-scenes";
    inline constexpr const char* kPresetLayoutId = "logic-presets";
    inline constexpr const char* kLogicLayoutId = "logic";

    /** Settings form: { "layout": "logic-scenes", "looper": { "stomp": "scene1", ... },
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

    /** The layout ids this version reads (and "": LoopMind 1.1.0 and older). Any other layout is
        from a later LoopMind. */
    inline bool isKnownLayout (const juce::String& layout) noexcept
    {
        return layout.isEmpty() || layout == kLayoutId || layout == kPresetLayoutId || layout == kLogicLayoutId;
    }

    /** Settings and saved presets share this migration. Replace only the defaults of
        the layout they came from, leaving edited assignments alone. A later LoopMind's layout is
        read as this one's: nothing in it is an old default to migrate. */
    inline Table fromVar (const juce::var& v)
    {
        auto table = defaults();
        auto layout = v.getProperty ("layout", "").toString();
        if (! isKnownLayout (layout))
            layout = kLayoutId;
        const bool beforePresetSwitches = layout != kLayoutId && layout != kPresetLayoutId;
        const bool beforeLogicLayout = beforePresetSwitches && layout != kLogicLayoutId;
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
                if (m == (int) BoardMode::Loop && layout != kLayoutId)
                {
                    const auto previous = beforePresetSwitches ? legacyLooperDefault (slot)
                                                               : presetCode (s - (int) BoardSlot::Stomp);
                    if (code == previous)
                        continue;   // original quick effect or preset: use the scene button
                }
                table[(size_t) m][(size_t) s] = code;
            }
        }
        return table;
    }

    /** toVar() for a table that was read from `read` (fromVar), keeping what this version does not
        know: a layout id, a stomp id ("scene7"), a switch or a section of a later LoopMind is
        written back as it was read, unless the switch was changed here. Pedalboard 1.3.0 read
        3.5.0's "scene1"-"scene4" as nothing and wrote "none" back; this keeps that from happening
        to the next new id. `read` not an object: plain toVar(). */
    inline juce::var toVar (const Table& table, const juce::var& read)
    {
        auto result = toVar (table);
        if (! read.isObject())
            return result;
        const auto parsed = fromVar (read);
        auto* root = result.getDynamicObject();
        for (const auto& [key, value] : read.getDynamicObject()->getProperties())
        {
            if (key.toString() == "layout")
            {
                if (! isKnownLayout (value.toString()))
                    root->setProperty (key, value);   // a later layout: its migrations are not ours to undo
                continue;
            }
            const int m = key.toString() == "looper" ? 0 : key.toString() == "pedalboard" ? 1 : -1;
            if (m < 0 || ! value.isObject())
            {
                root->setProperty (key, value.clone());   // a section this version does not know
                continue;
            }
            auto* modeObject = root->getProperty (key).getDynamicObject();
            for (const auto& [slotKey, saved] : value.getDynamicObject()->getProperties())
            {
                int s = 0;
                while (s < kNumBoardSlots && slotKey.toString() != boardSlotInfo ((BoardSlot) s).id)
                    ++s;
                if (s == kNumBoardSlots || ! isStompSlot ((BoardMode) m, (BoardSlot) s))
                {
                    modeObject->setProperty (slotKey, saved.clone());   // a switch this version gives no stompbox
                    continue;
                }
                const bool unknown = fromId (saved.toString()) == kNone && saved.toString() != id (kNone);
                if (unknown && table[(size_t) m][(size_t) s] == parsed[(size_t) m][(size_t) s])
                    modeObject->setProperty (slotKey, saved);   // an id of a later version, not changed here
            }
        }
        return result;
    }

    // The standalone FX plugin keeps the Logic assignments. Only the looper app
    // reserves A for recording. Upgrade the old bank defaults once per saved board.
    inline Table appFromVar (const juce::var& saved)
    {
        auto table = fromVar (saved);
        if (! isKnownLayout (saved.getProperty ("layout", "").toString()) || saved.hasProperty ("recordOnA"))
            return table;
        auto& fx = table[(size_t) BoardMode::Pedalboard];
        auto& up = fx[(size_t) BoardSlot::BankUp];
        auto& down = fx[(size_t) BoardSlot::BankDown];
        auto& a = fx[(size_t) BoardSlot::A];
        if (up == pedalCode (PedalAim::Gain)) up = pedalCode (PedalAim::DelayTime);
        if (down == pedalCode (PedalAim::DelayTime)) down = TrackSlot::AutoFunk;
        if (a == TrackSlot::AutoFunk) a = kNone;
        return table;
    }

    inline juce::var appToVar (const Table& table, const juce::var& read = {})
    {
        auto result = toVar (table, read);
        if (isKnownLayout (result.getProperty ("layout", "").toString()))
            result.getDynamicObject()->setProperty ("recordOnA", true);
        return result;
    }
} // namespace BoardStomps
} // namespace lm
