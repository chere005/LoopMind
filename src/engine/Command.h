#pragma once

#include "ClipBuffer.h"
#include <cstdint>

namespace lm
{
/** Message thread -> audio thread command. Trivially copyable, travels through a
    fixed-size lock-free FIFO. Buffer pointers transfer ownership to the engine. */
struct Command
{
    enum class Type : uint8_t
    {
        None,
        Action,             // i64 = lm::Action (keyboard shortcuts mirror footswitch actions)
        Cycle,              // track, scene
        TrackButton,        // direct keyboard track, flag = down
        Launch,             // track, scene: play a stopped clip
        StopTrack,          // track
        StopAll,
        LaunchScene,        // scene
        Undo,               // track, scene
        Redo,               // track, scene
        Select,             // track, scene
        Clear,              // track, scene
        Halve,              // track, scene
        Install,            // track, scene, a = audio, b = undo, i64 = length, channels, layerCount, value = exact period (0 = length)
        SwapBuffers,        // track, scene, a/b = new buffers, expected = old audio, gen, i64 = length, flag = keep undo, value = exact period (0 = unchanged)
        UndoInstall,        // track, scene, a = rebuilt audio for a partial-layer undo/redo, expected = current audio, gen
        WrapInstall,        // track, scene, a/b = audio/undo with the overshoot folded into the start, expected = current audio, gen
        TransportPlay,
        SetTempo,           // value = bpm
        SetTimeSignature,   // i64 = numerator, channels = denominator
        SetRecordingPreset, // track = LoopMode, scene = count-in bars, i64 = numerator, channels = denominator
        SetQuantize,        // i64
        SetMode,            // i64
        SetCountIn,         // i64 bars
        SetFreeBars,        // i64 (0 = auto)
        SetMetronome,       // i64 = on (channels 0: a project's, which leaves the click track's scene mutes)
        SetMetronomeLevel,  // value = linear gain
        SetMetronomeOutput, // legacy: i64 = first device channel of destination 1 (stereo)
        SetMetronomeRoute,  // track = destination index, i64 = first channel, channels, value = dB, flag = enabled
        SetMetronomeBeat,   // track = beat index, i64 = MetronomeBeat
        SetMetronomeSound,  // i64 = MetronomeSound
        SetMetronomeTiming, // i64 = MetronomeTiming
        SetMetronomeSubdivision, // i64 = MetronomeSubdivision
        SetMetronomeAccentLevel,  // value = relative dB
        SetMetronomeSubdivisionLevel, // value = relative dB
        SetFeedback,        // value
        SetDeviceLatency,   // i64 = input, channels = output, value = MIDI collection buffer (samples)
        SetCalibration,     // value = ms
        SetGridSize,        // track = num tracks, scene = num scenes, i64 = TrackSlots::unused
        SetMasterLength,    // i64
        ResetAll,
        SetSceneLoop,       // scene, i64 = loop length (0 = free), value = bpm (0 = from the length)
        // Loop-region editor (see LoopRegion.h). layerCount carries the edit session id.
        RegionEdit,         // track, scene, a/b = new audio + empty undo buffer, i64 = length, value = exact period,
                            // expected/gen = the clip the edit was built from, flag = first command of an apply
        RegionScene,        // scene, i64 = new scene loop length, value = its bpm (after the session's RegionEdits)
        RegionRevert,       // put the session's clips back as they were and forget the edit (Cancel)
        SetSceneMaster,     // scene, track = the clip that set the scene's loop (-1 = unknown)
        Overdub,            // track, scene: a playing clip starts an overdub layer, an overdubbing one plays
                            // (the clip menu: a track press mutes in the default press mode)
        SongRecordStart,    // i64 = song track mask, gen = device epoch
        SongRecordStop,     // gen = device epoch
        FadeSwap,           // track, scene, a/b = new audio + empty undo of the same length, expected = old audio, gen:
                            // the clip keeps playing in place and crossfades into the new audio (a loop stack's remix)
        MarkPrinted,        // track: its loops become final (printedFx), flag = now, else once its replay rack
                            // has faded out (an instrument slot emptied: InstrumentTracks::chooseSlot)
        ClearMoved,         // track, scene = a move's source, expected/gen = its audio and content version when it
                            // was copied, i64/layerCount = the copy's track/scene, installed = the copy's audio:
                            // cleared only if the copy is there and the source is as it was copied
        SetSceneMute,       // track, scene, flag = muted (TrackParams::mute too when the scene is active)
        SetSceneMutes       // scene, i64 = bit t: track t muted in the scene (its whole column)
    };

    Type type = Type::None;
    int track = 0;
    int scene = 0;
    int channels = 1;
    int layerCount = 1;
    int64_t i64 = 0;
    double value = 0.0;
    ClipBuffer* a = nullptr;
    ClipBuffer* b = nullptr;
    ClipBuffer* expected = nullptr;
    const ClipBuffer* installed = nullptr;   // ClearMoved only: never owned
    uint64_t gen = 0;
    bool flag = false;
};
} // namespace lm
