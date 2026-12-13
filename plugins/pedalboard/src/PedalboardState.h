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
    juce::var board;          // the switch table as last read (BoardStomps::toVar form), or void: what a later
                              // LoopMind wrote that this version does not know is saved back from it
    juce::var plugins;        // the app's user-plugin slots of a preset: kept, never run here
    juce::var midiMapping;    // MidiMapping::toVar() (the app's FBV mapping), or void = the built-in LoopMind profile
    juce::String namFile;     // the user's .nam capture (full path), or empty
    bool listenDirect = defaultListenDirect();
    float inputGainDb = 0.0f, outputGainDb = 0.0f;

    /** The default of "Listen to the FBV directly" for a fresh instance (a saved state's value wins):
        on for macOS (CoreMIDI shares ports) and on Windows in Audacity, which passes no MIDI to
        effects; off for other Windows hosts (the DAW owns the exclusive port and sends MIDI). */
    static bool defaultListenDirectFor (const juce::String& hostPathOrName, bool isMac) noexcept
    {
        return isMac || hostPathOrName.containsIgnoreCase ("audacity");
    }
    static bool defaultListenDirect() noexcept;   // this host (hostName()) and OS
    /** The host's path and name, set once by the processor before it builds its first state
        (juce::PluginHostType lives in the plugin module, which the offline tests do not link). */
    static juce::String& hostName() noexcept;

    /** The status line's second row: what the FBV port actually did, not the checkbox.
        `found` = FBV ports that exist, `opened` = opens that succeeded. */
    static juce::String fbvStatusText (bool listening, int found, int opened, const juce::StringArray& openNames)
    {
        if (! listening)
            return "FBV: host MIDI only";
        if (found <= 0)
            return "FBV: not found, host MIDI works";
        if (opened <= 0)
            return "FBV: couldn't open the port (in use?) - host MIDI still works";
        return "FBV: listening on " + openNames.joinIntoString (", ");
    }

    /** The switch table as saved: `table`, with what this version does not know kept from `board`. */
    juce::var boardVar() const { return BoardStomps::toVar (table, board); }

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
