#pragma once

#include "../engine/Metronome.h"
#include "../engine/Types.h"
#include "../midi/BoardStomps.h"
#include "../midi/Fcb1010Profile.h"
#include "PaneLayout.h"
#include <juce_core/juce_core.h>
#include <functional>
#include <map>
#include <optional>

namespace lm
{
class MidiMapping;

/** App-wide settings (not per project), stored as JSON in the user app-data folder:
    Windows %APPDATA%\LoopMind\settings.json, macOS ~/Library/Application Support/LoopMind/settings.json,
    Linux ~/.config/LoopMind/settings.json. */

struct AppSettings
{
    using MetronomeRoutes = std::array<MetronomeRoute, kMetronomeRouteCount>;

    juce::String audioDeviceState;      // audio::deviceStateToSave as text: audio only, no MIDI inputs
    double calibrationMs = 0.0;
    juce::String projectsDirectory;
    double maxClipSeconds = 120.0;
    double feedback = 1.0;
    double inputMonitorLevel = 1.0;     // live input monitoring level
    int metronomeOutput = -1;           // v0 single stereo output, migrated on first use
    bool hasMetronomeRoutes = false;
    juce::String metronomeRouteDevice;
    MetronomeRoutes metronomeRoutes = defaultMetronomeRoutes();
    juce::StringArray wantedMidiInputs; // device identifiers the user enabled
    juce::StringArray knownMidiInputs;  // every MIDI input seen (a new one is enabled when plugged in)
    juce::var keyboardControls;         // KeyboardHub::toVar(): pads, faders, knobs, buttons
    juce::String lastInstrument;        // preset id last chosen for an instrument track
    juce::var midiMappings;             // MidiMapping::toVar()
    juce::String lastProject;
    juce::String lastKeyboard;          // the keyboard last played: the Keys view shows it first
    /** The input most recently chosen in any track's input selector. A fresh project (app open,
        New project) starts its board input on it; new tracks start on the board input. */
    std::optional<TrackInput> lastTrackInput;
    /** Board A-D: SCENES (else TRACKS) and each mode's page of four (Engine::BoardSwitches).
        The pages are saved; the mode is not: A-D start on TRACKS at every launch. */
    bool boardSwitchScenes = false;
    int boardTrackPage = 0, boardScenePage = 0;
    /** The Behringer FCB1010's own pages (0 = 1-4, 1 = 5-8), independent of A-D (Engine::fcbPages). */
    int fcbTrackPage = 0, fcbScenePage = 0;
    /** The board mode (LOOPER / PEDALBOARD: FUNCTION 2, the screen switch, Tab) and which
        effect each stomp switch toggles in each mode. */
    BoardMode boardMode = BoardMode::Loop;
    /** The LOOP | SONG switch (docs/SONG-TRACKS.md): in Song mode Play / Record / A-D act on the SONG tracks. */
    bool songMode = false;
    BoardStomps::Table boardStomps = BoardStomps::appFromVar ({});
    juce::var boardStompsRead;   // the settings' table as loaded: what a later LoopMind wrote there is saved back
    /** First launch opens Tiles. Existing settings restore their panes and divider positions. */
    PaneLayout panes { PanePreset::Default };
    /** The footer board strip: full, hidden, or Auto for the visible panes. */
    FooterBoard footerBoard = FooterBoard::Auto;
    /** A track press on a playing loop: MUTE (mute / unmute) or OVERDUB (the 1.1.0 cycle), and
        when a press's mute / unmute lands (Engine::pressMode, Engine::muteTiming). */
    PressMode pressMode = PressMode::Mute;
    MuteTiming muteTiming = MuteTiming::Instant;
    /** How long a press that started a recording is held to undo the take (Engine::recordHoldSeconds). */
    double recordHoldSeconds = kDefaultRecordHoldSeconds;
    /** When launching another scene takes over (Engine::sceneSwitch). */
    SceneSwitch sceneSwitch = SceneSwitch::LoopEnd;
    /** Updates (src/update): look for one ~20 s after launch and every 12 h; a skipped version is not offered again. */
    bool updateAutoCheck = true;
    juce::String updateSkippedVersion;

    /** The input a new track starts on: the remembered one whenever the device has it enabled,
        else `selectedTrack`'s (the live track), else the first enabled input, skipping any that
        `available` rejects (missing or disabled on this device). */
    TrackInput newTrackInput (TrackInput selectedTrack, const std::function<bool (TrackInput)>& available) const;

    static juce::File defaultFile();
    bool load();
    bool load (const juce::File& file);
    bool save (const juce::File& file = defaultFile()) const;
    bool selectMetronomeRoutes (const juce::String& device, const MetronomeRoutes& defaults);
    void setMetronomeRoute (int index, MetronomeRoute);

private:
    /** LoopMind up to 5.0 kept the enabled MIDI inputs in the device state too, where JUCE would
        open them through the audio device manager again (see MidiInputRouter): they move out. */
    void takeMidiInputsFromDeviceState();

    std::map<juce::String, MetronomeRoutes> otherMetronomeRoutes;
};
} // namespace lm
