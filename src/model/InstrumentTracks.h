#pragma once

#include "Project.h"
#include "../instruments/Instrument.h"

#include <juce_core/juce_core.h>

#include <functional>
#include <memory>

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
        `macros` (optional) are restored; `freshFx` replaces the track's FX with defaultFx(). */
    void setInstrument (Engine&, ProjectInfo&, int track, int presetIndex,
                        const float* macros = nullptr, bool freshFx = false);
    /** Back to an audio-input track. */
    void clearInstrument (Engine&, int track);

    /** Appends a new track (after the last one) playing `presetIndex`. False with a message
        when every track is in use. The new track is selected. */
    bool addInstrumentTrack (Engine&, ProjectInfo&, int presetIndex, int& created, juce::String& error);

    /** { "preset": id, "macros": [...], "midiIn": device } or void for an audio track. */
    juce::var toVar (const Engine&, const ProjectInfo&, int track);
    void fromVar (Engine&, ProjectInfo&, int track, const juce::var&);

    /** Copy source's instrument (preset, macros, MIDI input) to target (duplicate track). */
    void copy (Engine&, ProjectInfo&, int source, int target);

    /** "Concert Grand", or "" for an audio track. */
    juce::String describe (const Engine&, int track);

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
