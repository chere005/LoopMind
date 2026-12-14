#pragma once

#include "Project.h"
#include "../instruments/Instrument.h"

#include <juce_core/juce_core.h>

#include <functional>
#include <memory>
#include <vector>

namespace lm
{
/** Message-thread helpers for instrument tracks: create / change / clear a track's
    built-in instrument, its default FX, and its project JSON. */
namespace InstrumentTracks
{
    /** The FX a fresh instrument track gets instead of the guitar amp / cab: EQ, then delay
        and reverb (bypassed, so the board's DELAY / REVERB switches toggle them). Pads get a
        gentle compressor in front. */
    FxStackConfig defaultFx (InstrumentEngine);

    /** Give `track` the preset (a pads bank switch keeps the instrument and its sound).
        `macros` (optional) are restored; `freshFx` gives the track defaultFx() as its FX (an
        audio track has none: the instrument brings its own). */
    void setInstrument (Engine&, ProjectInfo&, int track, int presetIndex,
                        const float* macros = nullptr, bool freshFx = false);
    /** Back to an audio-input track (the engine's side: the slot, its MIDI input, its switch).
        chooseSlot (kNoInstrument) also takes the instrument's FX and plugins away. */
    void clearInstrument (Engine&, int track);

    /** Appends a new track (after the last one) playing `presetIndex`. False with a message
        when every track is in use. The new track is selected. */
    bool addInstrumentTrack (Engine&, ProjectInfo&, int presetIndex, int& created, juce::String& error);

    /** { "slot": 1, "on": bool, "preset": id, "macros": [...], "midiIn": device } or void for
        an audio track. */
    juce::var toVar (const Engine&, const ProjectInfo&, int track);
    void fromVar (Engine&, ProjectInfo&, int track, const juce::var&);

    /** Copy source's instrument (preset, macros, MIDI input) to target (duplicate track). */
    void copy (Engine&, ProjectInfo&, int source, int target);

    /** "Concert Grand", or "" for an audio track. */
    juce::String describe (const Engine&, int track);

    //==========================================================================
    // The instrument slot: the first row of a track's FX panel and the Keys picker. A track
    // with an instrument in its slot records and monitors the instrument, through FX of its
    // own; "None" returns it to its audio input (the input it had is kept) and takes those FX
    // away: an audio track has none, it records the input chain (docs/INPUT-FX.md).

    /** chooseSlot() value of "None": the track records its audio input. */
    constexpr int kNoInstrument = -1;

    /** The picker's groups (Keys display; the mixer's slot menu uses the same order). */
    enum class PickerCategory : uint8_t { Pianos, Organs, Synths, MoogStyle, PadsDrums, Plugins, Count };
    constexpr int kPickerCategories = (int) PickerCategory::Count;
    const char* pickerCategoryName (PickerCategory) noexcept;
    /** The group of a built-in preset (never Plugins). */
    PickerCategory pickerCategory (int presetIndex) noexcept;
    /** Built-in presets of a group, in picker order (Plugins: empty, the app lists those). */
    std::vector<int> presetsIn (PickerCategory);
    /** Every built-in preset in picker order (what next / previous step through). */
    std::vector<int> pickerOrder();

    /** Put `presetIndex` in the track's slot (kNoInstrument: empty it, back to the audio
        input: the instrument's FX and plugins go with it, and its loops play as recorded). An
        audio track becoming an instrument track gets defaultFx() (amp / cab off); an
        instrument track keeps its FX. The slot is switched on. Its MON: a track going back to
        its input takes it when it is the selected track, else only when no other track
        monitors that input; a track that leaves its input hands MON to a track that stays on
        it. False if nothing changed. */
    bool chooseSlot (Engine&, ProjectInfo&, int track, int presetIndex);
    /** The slot's On switch (TrackParams::instrumentOn): off = the instrument is silent. */
    void setSlotOn (Engine&, int track, bool on);
    bool isSlotOn (const Engine&, int track);
    /** Next (+1) / previous (-1) built-in preset on the track's instrument, wrapping in
        pickerOrder(). Returns the new preset, or -1 (an audio track or a plugin instrument). */
    int stepPreset (Engine&, ProjectInfo&, int track, int step);
    /** The track the Keys picker edits: the selected track if it plays an instrument, else
        the keyboard's focus track, else the selected track (picking makes it an instrument
        track). */
    int keysTrack (const Engine&);
    /** True for an "instrument" object written before the slot (the instrument was chosen in
        the input selector): fromVar() migrates it into the slot. */
    bool isLegacyVar (const juce::var&);

    /** Plugin instruments (src/plugins) live in the same per-track instrument slot. The app
        installs these so projects and duplicate-track keep them: save() gives the plugin's
        identity + state, load() builds an instrument from it (a "Missing: ..." placeholder
        that keeps the state when the plugin is not installed). Message thread. */
    struct PluginHooks
    {
        std::function<juce::var (const Instrument&)> save;
        std::function<std::unique_ptr<Instrument> (const juce::var&)> load;
    };
    PluginHooks& pluginHooks();
}
} // namespace lm
