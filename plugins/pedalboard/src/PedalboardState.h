#pragma once

#include "PedalboardChain.h"
#include "model/FxPresetData.h"

namespace lm
{
/** Everything the plugin saves (host project state, and what Import / Export preset carry).

    The sound is the app's preset JSON (model/FxPresetData: format "loopmind-fx-preset", the fx
    stack, the board's switch table by effect id), so a preset saved here loads in LoopMind and a
    preset saved there loads here. The plugin's own settings ride in one extra object of that same
    JSON ("loopmindPedalboard": the NAM file, the FBV listening toggle, the effect order, the FBV
    mapping in the app's own format, the gains); LoopMind ignores keys it does not know, and
    `toPresetVar()` leaves it out. */
struct PedalboardState
{
    juce::String name = "Pedalboard";
    PedalboardChain chain = PedalboardChain::standard();
    BoardStomps::Table table = BoardStomps::defaults();   // [BoardMode][BoardSlot], by effect id when saved
    juce::var plugins;        // the app's user-plugin slots of a preset: kept, never run here
    juce::var midiMapping;    // MidiMapping::toVar() (the app's FBV mapping), or void = the built-in LoopMind profile
    juce::String namFile;     // the user's .nam capture (full path), or empty
    bool listenDirect = defaultListenDirect();
    float inputGainDb = 0.0f, outputGainDb = 0.0f;

    static bool defaultListenDirect() noexcept
    {
       #if JUCE_MAC
        return true;    // CoreMIDI shares ports
       #else
        return false;   // MIDI ports are exclusive: the DAW owns the FBV, MIDI arrives through the host
       #endif
    }

    /** The app's preset form: format, name, fx, board (and plugins when the preset had them). */
    juce::var toPresetVar() const;
    /** The plugin's saved state: the preset form plus "loopmindPedalboard". */
    juce::var toStateVar() const;
    juce::String toStateText() const;

    /** A preset (an app preset file, or a factory one) as plugin state: its sound and switch table
        replace this one's; the plugin's own settings stay. A preset with no board leaves the table. */
    void applyPreset (const FxPreset&);
    /** Reads the app's preset JSON, or a plugin state (they are one format). False when it is neither. */
    bool fromVar (const juce::var&);
    bool fromStateText (const juce::String&);

    /** The row of `table` the plugin uses (PEDALBOARD). */
    int stompFor (BoardSlot slot) const noexcept { return table[(size_t) BoardMode::Pedalboard][(size_t) slot]; }
    void assign (BoardSlot slot, int stompCode) noexcept { table[(size_t) BoardMode::Pedalboard][(size_t) slot] = stompCode; }
};

/** The slot of `slot` in `chain` that its assignment names, or -1: by effect id, so it is the same
    effect after any reorder, insert or remove. A pedal target resolves to the effect it plays. */
int resolveAssignment (const PedalboardChain& chain, const BoardStomps::Table& table, BoardSlot slot);

constexpr const char* kPedalboardStateKey = "loopmindPedalboard";
} // namespace lm
